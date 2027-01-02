/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The box tree: built from the DOM and the computed styles, with anonymous
 * blocks where a block holds both block and inline children, then laid out
 * from the root and given absolute positions (relatively positioned boxes
 * shifted by their offsets), and its out-of-flow boxes placed.  An inline
 * block is a block box marked atomic, which counts as inline content.
 */

#include "layout/layout.h"
#include "layout/profile.h"
#include "layout/ahead.h"
#include "layout/fork.h"
#include "css/intern.h"
#include "base/stats.h"
#include "base/unicode.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(CSS_BACKGROUND_LAYERS <= 8, "a mask layer has a bit of a box's mask_elements");

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the box serials under a lock.  Clang notes that such an
 * operation is slower than a lock-free one, which that target accepts.  The
 * serials stay within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/* The list markers of list-style-type, as UTF-16. */
#define BOX_BULLET_DISC		0x2022U
#define BOX_BULLET_CIRCLE	0x25e6U
#define BOX_BULLET_SQUARE	0x25aaU
#define BOX_DISCLOSURE_CLOSED	0x25b8U
#define BOX_DISCLOSURE_OPEN	0x25beU

/* The farthest an overflow-clip-margin reaches, in pixels. */
#define BOX_CLIP_MARGIN_MAX	1048576.0f

/* The most boxes of one 3D rendering context's chain whose transforms are put together; those farther up count as flat. */
#define BOX_CHAIN_MAX		32

/* How deep the pairs of bidirectional formatting characters of one text nest (the isolates inline.c keeps apart). */
#define BOX_BIDI_DEPTH		60

/* The slots of the first table of the styles boxes share (a power of two). */
#define BOX_SHARED_STYLES_MIN	64U

/*
 * Where the walk over a block's inline content has got to: the forced
 * breaks passed, the last box of the content walked so far, the last one
 * that is not collapsible whitespace (whitespace may leave no fragment), and
 * the line to start looking for their fragments from (the lines holding the
 * content only advance along the walk).
 */
struct box_static_walk {
	size_t breaks;
	const struct layout_box *before;
	const struct layout_box *solid;
	size_t line;
};

/* The kana in their two orders, as offsets from U+3000; a katakana is 0x60 past its hiragana. */
static const uint8_t box_kana[48] = {
	0x42U, 0x44U, 0x46U, 0x48U, 0x4aU, 0x4bU, 0x4dU, 0x4fU, 0x51U, 0x53U, 0x55U, 0x57U, 0x59U, 0x5bU, 0x5dU, 0x5fU,
	0x61U, 0x64U, 0x66U, 0x68U, 0x6aU, 0x6bU, 0x6cU, 0x6dU, 0x6eU, 0x6fU, 0x72U, 0x75U, 0x78U, 0x7bU, 0x7eU, 0x7fU,
	0x80U, 0x81U, 0x82U, 0x84U, 0x86U, 0x88U, 0x89U, 0x8aU, 0x8bU, 0x8cU, 0x8dU, 0x8fU, 0x90U, 0x91U, 0x92U, 0x93U
};
static const uint8_t box_iroha[47] = {
	0x44U, 0x8dU, 0x6fU, 0x6bU, 0x7bU, 0x78U, 0x68U, 0x61U, 0x8aU, 0x6cU, 0x8bU, 0x92U, 0x8fU, 0x4bU, 0x88U, 0x5fU,
	0x8cU, 0x5dU, 0x64U, 0x6dU, 0x6aU, 0x89U, 0x80U, 0x46U, 0x90U, 0x6eU, 0x4aU, 0x4fU, 0x84U, 0x7eU, 0x51U, 0x75U,
	0x53U, 0x48U, 0x66U, 0x42U, 0x55U, 0x4dU, 0x86U, 0x81U, 0x7fU, 0x57U, 0x91U, 0x72U, 0x82U, 0x5bU, 0x59U
};

/* The ten digits as ideographs, for cjk-decimal. */
static const uint16_t box_ideograph_digits[10] = { 0x3007U, 0x4e00U, 0x4e8cU, 0x4e09U, 0x56dbU, 0x4e94U, 0x516dU, 0x4e03U, 0x516bU, 0x4e5dU };

/* One value of an additive counter style and the letters that stand for it (ended by 0). */
struct box_additive {
	int value;
	uint16_t letters[3];
};

/* The Hebrew letters of the numbers up to 400; 15 and 16 are not written with the letters of 10 and 5 or 6 (the names of God). */
static const struct box_additive box_hebrew[] = {
	{ 400, { 0x05eaU } }, { 300, { 0x05e9U } }, { 200, { 0x05e8U } }, { 100, { 0x05e7U } }, { 90, { 0x05e6U } },
	{ 80, { 0x05e4U } }, { 70, { 0x05e2U } }, { 60, { 0x05e1U } }, { 50, { 0x05e0U } }, { 40, { 0x05deU } },
	{ 30, { 0x05dcU } }, { 20, { 0x05dbU } }, { 19, { 0x05d9U, 0x05d8U } }, { 18, { 0x05d9U, 0x05d7U } },
	{ 17, { 0x05d9U, 0x05d6U } }, { 16, { 0x05d8U, 0x05d6U } }, { 15, { 0x05d8U, 0x05d5U } }, { 10, { 0x05d9U } },
	{ 9, { 0x05d8U } }, { 8, { 0x05d7U } }, { 7, { 0x05d6U } }, { 6, { 0x05d5U } }, { 5, { 0x05d4U } },
	{ 4, { 0x05d3U } }, { 3, { 0x05d2U } }, { 2, { 0x05d1U } }, { 1, { 0x05d0U } }, { 0, { 0U } }
};

/* The Georgian letters of the numbers up to 10000. */
static const struct box_additive box_georgian[] = {
	{ 10000, { 0x10f5U } }, { 9000, { 0x10f0U } }, { 8000, { 0x10efU } }, { 7000, { 0x10f4U } }, { 6000, { 0x10eeU } },
	{ 5000, { 0x10edU } }, { 4000, { 0x10ecU } }, { 3000, { 0x10ebU } }, { 2000, { 0x10eaU } }, { 1000, { 0x10e9U } },
	{ 900, { 0x10e8U } }, { 800, { 0x10e7U } }, { 700, { 0x10e6U } }, { 600, { 0x10e5U } }, { 500, { 0x10e4U } },
	{ 400, { 0x10f3U } }, { 300, { 0x10e2U } }, { 200, { 0x10e1U } }, { 100, { 0x10e0U } }, { 90, { 0x10dfU } },
	{ 80, { 0x10deU } }, { 70, { 0x10ddU } }, { 60, { 0x10f2U } }, { 50, { 0x10dcU } }, { 40, { 0x10dbU } },
	{ 30, { 0x10daU } }, { 20, { 0x10d9U } }, { 10, { 0x10d8U } }, { 9, { 0x10d7U } }, { 8, { 0x10f1U } },
	{ 7, { 0x10d6U } }, { 6, { 0x10d5U } }, { 5, { 0x10d4U } }, { 4, { 0x10d3U } }, { 3, { 0x10d2U } },
	{ 2, { 0x10d1U } }, { 1, { 0x10d0U } }, { 0, { 0U } }
};

/* The twelve earthly branches and the ten heavenly stems. */
static const uint16_t box_earthly_branches[12] = { 0x5b50U, 0x4e11U, 0x5bc5U, 0x536fU, 0x8fb0U, 0x5df3U, 0x5348U, 0x672aU, 0x7533U, 0x9149U, 0x620cU, 0x4ea5U };
static const uint16_t box_heavenly_stems[10] = { 0x7532U, 0x4e59U, 0x4e19U, 0x4e01U, 0x620aU, 0x5df1U, 0x5e9aU, 0x8f9bU, 0x58ecU, 0x7678U };

/* The letters of the alphabetic Hangul and Ethiopic styles, in their order. */
static const uint32_t box_hangul[14] = { 0xac00U, 0xb098U, 0xb2e4U, 0xb77cU, 0xb9c8U, 0xbc14U, 0xc0acU, 0xc544U, 0xc790U, 0xcc28U, 0xce74U, 0xd0c0U, 0xd30cU, 0xd558U };
static const uint32_t box_hangul_consonants[14] = { 0x3131U, 0x3134U, 0x3137U, 0x3139U, 0x3141U, 0x3142U, 0x3145U, 0x3147U, 0x3148U, 0x314aU, 0x314bU, 0x314cU, 0x314dU, 0x314eU };
static const uint32_t box_halehame[26] = { 0x1200U, 0x1208U, 0x1210U, 0x1218U, 0x1220U, 0x1228U, 0x1230U, 0x1240U, 0x1260U, 0x1270U, 0x1280U, 0x1290U, 0x12a0U, 0x12a8U, 0x12c8U, 0x12d0U, 0x12d8U, 0x12e8U, 0x12f0U, 0x1308U, 0x1320U, 0x1330U, 0x1338U, 0x1340U, 0x1348U, 0x1350U };
static const uint32_t box_halehame_am[33] = { 0x1200U, 0x1208U, 0x1210U, 0x1218U, 0x1220U, 0x1228U, 0x1230U, 0x1238U, 0x1240U, 0x1260U, 0x1270U, 0x1278U, 0x1280U, 0x1290U, 0x1298U, 0x12a0U, 0x12a8U, 0x12b8U, 0x12c8U, 0x12d0U, 0x12d8U, 0x12e0U, 0x12e8U, 0x12f0U, 0x1300U, 0x1308U, 0x1320U, 0x1328U, 0x1330U, 0x1338U, 0x1340U, 0x1348U, 0x1350U };
static const uint32_t box_halehame_ti_er[31] = { 0x1200U, 0x1208U, 0x1210U, 0x1218U, 0x1228U, 0x1230U, 0x1238U, 0x1240U, 0x1250U, 0x1260U, 0x1270U, 0x1278U, 0x1290U, 0x1298U, 0x12a0U, 0x12a8U, 0x12b8U, 0x12c8U, 0x12d0U, 0x12d8U, 0x12e0U, 0x12e8U, 0x12f0U, 0x1300U, 0x1308U, 0x1320U, 0x1328U, 0x1330U, 0x1338U, 0x1348U, 0x1350U };
static const uint32_t box_halehame_ti_et[34] = { 0x1200U, 0x1208U, 0x1210U, 0x1218U, 0x1220U, 0x1228U, 0x1230U, 0x1238U, 0x1240U, 0x1250U, 0x1260U, 0x1270U, 0x1278U, 0x1280U, 0x1290U, 0x1298U, 0x12a0U, 0x12a8U, 0x12b8U, 0x12c8U, 0x12d0U, 0x12d8U, 0x12e0U, 0x12e8U, 0x12f0U, 0x1300U, 0x1308U, 0x1320U, 0x1328U, 0x1330U, 0x1338U, 0x1340U, 0x1348U, 0x1350U };

/* One East Asian counter style that writes a number with the names of its places (CSS Counter Styles 3 section 7). */
struct box_cjk_style {
	uint16_t digits[10];
	uint16_t places[3];		/* Ten, hundred, thousand. */
	uint16_t groups[2];		/* Ten thousand, a hundred million. */
	uint16_t negative[7];		/* What stands before a negative number, ended by 0. */
	int limit;			/* The greatest number written this way, on both sides of 0; others are cjk-decimal. */
	int omit;			/* A one before a place or a group's name is left out. */
	int ten_omit;			/* The one of a leading ten is left out. */
	int zeros;			/* A zero stands for the places left empty between digits. */
	int spaced;			/* A space stands between the groups. */
};

static const struct box_cjk_style box_simp_informal = {
	{ 0x96f6U, 0x4e00U, 0x4e8cU, 0x4e09U, 0x56dbU, 0x4e94U, 0x516dU, 0x4e03U, 0x516bU, 0x4e5dU }, { 0x5341U, 0x767eU, 0x5343U }, { 0x4e07U, 0x4ebfU }, { 0x8d1fU, 0U }, 2147483647, 0, 1, 1, 0
};
static const struct box_cjk_style box_simp_formal = {
	{ 0x96f6U, 0x58f9U, 0x8d30U, 0x53c1U, 0x8086U, 0x4f0dU, 0x9646U, 0x67d2U, 0x634cU, 0x7396U }, { 0x62feU, 0x4f70U, 0x4edfU }, { 0x4e07U, 0x4ebfU }, { 0x8d1fU, 0U }, 2147483647, 0, 0, 1, 0
};
static const struct box_cjk_style box_trad_informal = {
	{ 0x96f6U, 0x4e00U, 0x4e8cU, 0x4e09U, 0x56dbU, 0x4e94U, 0x516dU, 0x4e03U, 0x516bU, 0x4e5dU }, { 0x5341U, 0x767eU, 0x5343U }, { 0x842cU, 0x5104U }, { 0x8ca0U, 0U }, 2147483647, 0, 1, 1, 0
};
static const struct box_cjk_style box_trad_formal = {
	{ 0x96f6U, 0x58f9U, 0x8cb3U, 0x53c3U, 0x8086U, 0x4f0dU, 0x9678U, 0x67d2U, 0x634cU, 0x7396U }, { 0x62feU, 0x4f70U, 0x4edfU }, { 0x842cU, 0x5104U }, { 0x8ca0U, 0U }, 2147483647, 0, 0, 1, 0
};
static const struct box_cjk_style box_japanese_informal = {
	{ 0x3007U, 0x4e00U, 0x4e8cU, 0x4e09U, 0x56dbU, 0x4e94U, 0x516dU, 0x4e03U, 0x516bU, 0x4e5dU }, { 0x5341U, 0x767eU, 0x5343U }, { 0U }, { 0x30deU, 0x30a4U, 0x30caU, 0x30b9U, 0U }, 9999, 1, 0, 0, 0
};
static const struct box_cjk_style box_japanese_formal = {
	{ 0x96f6U, 0x58f1U, 0x5f10U, 0x53c2U, 0x56dbU, 0x4f0dU, 0x516dU, 0x4e03U, 0x516bU, 0x4e5dU }, { 0x62feU, 0x767eU, 0x9621U }, { 0U }, { 0x30deU, 0x30a4U, 0x30caU, 0x30b9U, 0U }, 9999, 0, 0, 0, 0
};
static const struct box_cjk_style box_korean_hangul = {
	{ 0xc601U, 0xc77cU, 0xc774U, 0xc0bcU, 0xc0acU, 0xc624U, 0xc721U, 0xce60U, 0xd314U, 0xad6cU }, { 0xc2edU, 0xbc31U, 0xcc9cU }, { 0xb9ccU, 0xc5b5U }, { 0xb9c8U, 0xc774U, 0xb108U, 0xc2a4U, 0x0020U, 0U }, 2147483647, 0, 0, 0, 1
};
static const struct box_cjk_style box_korean_hanja_informal = {
	{ 0x96f6U, 0x4e00U, 0x4e8cU, 0x4e09U, 0x56dbU, 0x4e94U, 0x516dU, 0x4e03U, 0x516bU, 0x4e5dU }, { 0x5341U, 0x767eU, 0x5343U }, { 0x842cU, 0x5104U }, { 0xb9c8U, 0xc774U, 0xb108U, 0xc2a4U, 0x0020U, 0U }, 2147483647, 1, 0, 0, 1
};
static const struct box_cjk_style box_korean_hanja_formal = {
	{ 0x96f6U, 0x58f9U, 0x8cb3U, 0x53c3U, 0x56dbU, 0x4e94U, 0x516dU, 0x4e03U, 0x516bU, 0x4e5dU }, { 0x62feU, 0x767eU, 0x4edfU }, { 0x842cU, 0x5104U }, { 0xb9c8U, 0xc774U, 0xb108U, 0xc2a4U, 0x0020U, 0U }, 2147483647, 0, 0, 0, 1
};

static void layout_measure_font(struct text_system *text, uint32_t scope, const struct css_zero_font *font, struct text_font *picked);
static int box_clips_table_whole(const struct layout_box *box);
static const struct layout_box *box_first_body(const struct layout_box *box);
static int box_root_flow(struct layout_tree *tree, struct layout_box *root);
static int box_wants_own_tracks(const struct css_style *style);
static struct css_track *box_copy_tracks(struct layout_tree *tree, const struct css_track *tracks, int count, int capacity);
static int box_own_effects(struct layout_tree *tree, struct css_style *style);
static int box_own_shape(struct layout_tree *tree, const struct css_shape **shape);
static int box_find_layer_images(struct layout_tree *tree, struct layout_box *box);
static int box_font_memo_holds(const struct layout_font_memo *memo, uint64_t serial, const struct css_style *style, float optical, int default_face);
static int box_font_feature(const struct css_style *style, const char *name);
static unsigned box_font_caps(int caps);
static int box_own_rooms(struct layout_tree *tree, struct layout_box *box, struct css_style *style);
static int box_intrinsic_unit(int unit);
static int box_writable(const struct css_style *style, const struct dom_node *node, const struct layout_box *parent, int replaced, int out_of_flow, int floating, int atomic);
static void box_mark_writable(struct layout_tree *tree, struct layout_box *box);
static void box_mark_first_line(struct layout_tree *tree, struct layout_box *box);
static void box_mark_vertical(struct layout_tree *tree);
static void box_fonts_prepare(struct layout_tree *tree, const struct layout_tree *previous);
static void box_fonts_prepare_box(struct layout_tree *tree, const struct layout_box *box);
static void box_within_combine(struct css_engine *css, struct layout_box *box, uint64_t serial, int every);
static int box_picture_still(const struct layout_box *box);
static unsigned box_within_own(struct css_engine *css, const struct layout_box *box);
static int box_fonts_inline_level(const struct layout_box *box);
static int box_positioned_inline(const struct layout_box *box);
static int box_makes_context(const struct layout_box *box, const struct css_style *style);
static void box_mark_below(struct layout_tree *tree, struct layout_box *top);
static void box_forget_size(struct dom_element *element, const struct css_style *style);
static int box_build_element(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *parent_style, struct layout_box *parent, int depth);
static int box_build_contents(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *style, struct layout_box *parent, int depth);
static int box_build_backdrop(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *element_style, struct layout_box *parent);
static int box_build_pseudo(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *from, struct layout_box *box, int pseudo, int depth);
static int box_pseudo_text(struct layout_tree *tree, struct layout_box *generated, const struct css_style *style, struct wb_units *text);
static int box_pseudo_image(struct layout_tree *tree, struct layout_box *generated, const struct css_style *style, const struct vm_string *url, float density);
static int box_img_has_source(const struct dom_element *element, const struct css_style *style);
static int box_build_broken_alt(struct layout_tree *tree, struct layout_box *box, const struct css_style *style, const struct vm_string *text);
static struct layout_counter *box_counter_scoped(struct layout_tree *tree, const struct vm_string *key);
static void box_counter_read_note(struct layout_tree *tree, const struct vm_string *key);
static uint32_t box_counter_values(const struct layout_tree *tree, const struct vm_string *key);
static void box_counter_reads_keep(struct layout_tree *tree, struct layout_box *box);
static void box_counter_reads_give(struct layout_tree *tree, size_t saved_mark);
static void box_counter_reads_close(struct layout_tree *tree);
static void box_counters_apply(struct layout_tree *tree, const struct dom_element *element, const struct css_style *style, int depth);
static void box_counters_leave(struct layout_tree *tree, int depth);
static int box_style_counts(const struct css_style *style);
static int box_build_children(struct layout_tree *tree, struct css_engine *css, struct dom_node *node, const struct css_style *style, struct layout_box *box, int depth);
static int box_build_child(struct layout_tree *tree, struct css_engine *css, struct dom_node *child, const struct css_style *style, struct layout_box *box, int depth);
static uint64_t box_style_hash(const struct css_style *style);
static const struct css_style *box_shared_style(const struct layout_tree *tree, const struct css_style *style);
static void box_share_style(struct layout_tree *tree, const struct css_style *style);
static struct layout_box *box_new(struct layout_tree *tree, int kind, struct dom_node *node, const struct css_style *style, int writable);
static int box_find_mask(struct layout_tree *tree, struct layout_box *box);
static const struct img_bitmap *box_find_mask_picture(struct layout_tree *tree, struct layout_box *box, int index, const struct vm_string *url);
static void box_append(struct layout_box *parent, struct layout_box *child);
static int box_holds_bidi_controls(const uint16_t *text, size_t length);
static int box_split_bidi(struct layout_tree *tree, struct layout_box *box, int depth);
static int box_split_bidi_text(struct layout_tree *tree, struct layout_box *parent, struct layout_box *text);
static int box_bidi_first_strong(const uint16_t *text, size_t length);
static int box_is_inline_level(const struct layout_box *box);
static int box_is_whitespace(const struct layout_box *box);
static int box_details_style(struct css_engine *css, struct dom_element *element, const struct css_style *given, struct css_style **out);
static int box_details_summary(struct layout_tree *tree, struct dom_element *element, struct layout_box *box, struct layout_box **out);
static int box_optgroup_label(struct layout_tree *tree, struct dom_element *element, struct layout_box *box);
static int box_details_content(struct layout_tree *tree, struct layout_box *box, const struct css_style *style, const struct layout_box *made);
static int box_first_letter(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *box);
static int box_first_line(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *box);
static int box_marker_pseudo(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *box);
static int box_marker_content(struct layout_tree *tree, const struct dom_element *element, struct layout_box *box, const struct css_style *marker);
static int box_content_item_text(struct layout_tree *tree, const struct dom_element *element, const struct css_style *style, const struct css_content_item *item, struct wb_units *text);
static int box_control_part(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *style, const struct css_style *parent, struct layout_box *box, int pseudo, const struct layout_box **out);
static int box_build_gauge(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *box);
static int box_gauge_part(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *parent, int pseudo, struct layout_box **out);
static int box_first_letter_in(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *parent, int depth, int *done);
static int box_first_letter_part(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *parent, struct layout_box *child, size_t end);
static int box_is_break(const struct layout_box *box);
static int box_is_blank(const struct layout_box *box);
static int box_fix_children(struct layout_tree *tree, struct layout_box *box);
static int box_split_hoist(struct layout_tree *tree, struct layout_box *box);
static int box_split_inline(struct layout_tree *tree, struct layout_box *split);
static int box_split_edge(const struct layout_box *split, int end);
static struct layout_box *box_split_part(struct layout_tree *tree, struct layout_box *split, int edges);
static void box_split_take(struct layout_box *part, struct layout_box *from);
static void box_split_move(struct layout_box *part, struct layout_box *walk, struct layout_box *stop);
static int box_table_fix(struct layout_tree *tree, struct layout_box *box);
static int box_table_children(struct layout_tree *tree, struct layout_box *box);
static int box_wrap_tables(struct layout_tree *tree, struct layout_box *box);
static int box_table_column(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *style, struct layout_box *parent);
static int box_table_column_add(struct layout_tree *tree, struct layout_box *table, const struct css_style *style, const struct css_length *group, int span);
static int box_is_table_part(const struct layout_box *box);
static struct layout_box *box_anonymous_of(struct layout_tree *tree, const struct layout_box *parent, int display);
static int box_flex_items(struct layout_tree *tree, struct layout_box *box);
static int box_transition_hold(struct layout_tree *tree, struct layout_box *top);
static void box_transition_forget(struct css_engine *css, const struct dom_element *element, const struct layout_transition_name *name, int from);
static void box_transition_forget_names(struct css_engine *css, const struct dom_element *element, const struct layout_transition *transition);
static int box_build_transition(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *root);
static void box_anonymous_style(const struct css_style *parent, struct css_style *style);
static int box_marker(struct layout_tree *tree, struct layout_box *box, int number);
static int box_marker_picture(struct layout_tree *tree, const struct layout_box *item, const struct img_bitmap **image, const struct css_gradient **gradient, layout_unit *width, layout_unit *height);
static int box_inline_marker_picture(struct layout_tree *tree, struct layout_box *box);
static int box_marker_text(const struct layout_box *item, int number, struct wb_units *text, int *tight);
static int box_append_cjk_decimal(struct wb_units *text, int value);
static int box_append_cjk(struct wb_units *text, int value, const struct box_cjk_style *style);
static int box_append_additive(struct wb_units *text, int value, const struct box_additive *table);
static int box_append_hebrew(struct wb_units *text, int value);
static int box_append_armenian(struct wb_units *text, int value, uint16_t first);
static int box_append_ethiopic(struct wb_units *text, int value);
static uint32_t box_counter_suffix(int counter_style, int *tight);
static void box_marker_visual(struct wb_units *text);
static int box_inline_marker(struct layout_tree *tree, struct layout_box *box, int number);
static void box_list_end_take(struct layout_tree *tree, const struct dom_element *element, struct layout_box *box, int depth);
static void box_list_end_give(struct layout_tree *tree, const struct dom_element *element, const struct layout_box *box, int depth);
static struct layout_box *box_marker_target(struct layout_box *item);
static void box_marker_drop(struct layout_box *box);
static void box_marker_changed(struct layout_box *target, struct layout_box *top);
static void box_relative_offset(const struct layout_box *box, layout_unit *dx, layout_unit *dy);
static void box_relative_basis(const struct layout_box *box, const struct layout_box *containing, layout_unit *width, layout_unit *height, int *definite);
static void box_relative_within(const struct layout_box *box, const struct layout_box *containing, layout_unit *dx, layout_unit *dy);
static void box_relative_insets(struct layout_box *box, const struct layout_box *containing);
static void box_inline_relative(struct layout_box *block);
static void box_transform_reference(const struct layout_box *box, layout_unit *offset_x, layout_unit *offset_y, layout_unit *width, layout_unit *height);
static const struct layout_box *box_perspective(const struct layout_box *box);
static int box_depth_map(const struct layout_box *box, const struct layout_box *root, const struct layout_box *viewer, struct layout_paint_map *out);
static int box_map(const struct layout_box *box, const struct layout_box *root, struct layout_paint_map *out);
static int box_transformed(const struct layout_box *box);
static void box_transform_origin(const struct layout_box *box, layout_unit *x, layout_unit *y);
static void box_eye(const struct layout_box *viewer, layout_unit *x, layout_unit *y);
static void box_chain_matrix(const struct layout_box *box, const struct layout_box *root, int seen, double *m, double *moved_x, double *moved_y);
static void box_multiply3d(double *m, const double *right);
static void box_translate3d(double *m, double x, double y);
static int box_chain_facing(const struct layout_box *box, const struct layout_box *root);
static void box_transform_offset(struct layout_box *box, layout_unit x, layout_unit y, layout_unit *dx, layout_unit *dy);
static void box_piece_place(const struct layout_box *block, struct layout_line *line, const struct layout_fragment *fragment);
static int box_patch_colors(struct layout_tree *tree, struct layout_box *box, const struct css_style *from);
static int box_transform_patchable(const struct layout_tree *tree, const struct layout_box *box, const struct css_style *from);
static int box_transform_held(const struct layout_box *box, layout_unit dx, layout_unit dy, int turned);
static int box_transform_contained(const struct layout_box *box, int still, int depth);
static void box_transform_place(struct layout_box *box, layout_unit *moved_x, layout_unit *moved_y);
static int box_styles_paint_same(const struct css_style *style, const struct css_style *with);
static void box_transform_take(struct css_style *style, const struct css_style *from, struct css_transform_op *ops);
static layout_unit box_transform_reach(const struct layout_box *box);
static void box_transform_translation(const struct layout_box *box, const struct css_style *style, layout_unit *dx, layout_unit *dy);
static void box_static_inline(const struct layout_box *block, struct layout_box *box, layout_unit x, layout_unit y, struct box_static_walk *walk);
static void box_static_line(const struct layout_box *block, struct layout_box *child, layout_unit x, layout_unit y, struct box_static_walk *walk);
static int box_static_within(const struct layout_box *box, const struct layout_box *outer, const struct layout_box *block);
static int box_static_opened(const struct layout_box *child, const struct layout_box *block, const struct layout_box *before);
static int box_line_right(const struct layout_line *line, const struct layout_box *block, layout_unit *right);
static layout_unit box_empty_line_start(const struct layout_box *block, int first, int *end);
static int box_unskip_relative(const struct css_length *length);
static int box_unskip_fits(const struct layout_box *holder);
static struct layout_box *box_unskip_stub(struct layout_tree *tree, const struct css_style *style);
static int box_unskip_apart(const struct layout_box *box, int depth);
static int box_unskip_above(struct css_engine *css, struct dom_element *element, struct css_style **out, int *depth);
static int box_unskip_within(struct layout_tree *tree, struct css_engine *css, const struct layout_box *holder, int *made);
static int box_document_passed(const struct layout_tree *tree);
static int box_passes(const struct layout_box *box, layout_unit bottom);
static void box_document_measure(struct layout_tree *tree);
static void box_tree_open(struct layout_tree *tree, const struct layout_tree *previous, size_t slack, int cached, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, int unskip);
static int box_build_tree(struct layout_tree *tree, const struct layout_tree *previous, size_t slack, int cached, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, int unskip);

/* How many of the outermost boxes are looked at for one that reaches below the document. */
#define BOX_PASSED_LOOKED	256

/* The number the next tree gets (boxes carry the number of the tree that made them). */
static uint64_t box_serial;

/* Whether the environment asks to stop at a style written late (BROWSER_LAYOUT_LATE_ABORT is 1), read once for the process. */
static struct wb_once box_late_abort_once = WB_ONCE_INIT;
static int box_late_abort;

static void box_late_abort_read(void *argument);

/*
 * Starts an empty tree for a viewport of width by height pixels, for the boxes of a document (box_build_tree takes the
 * boxes of previous where nothing changed, within slack; unskip makes the content of the boxes with content-visibility
 * hidden too).
 */
static void
box_tree_open(
	struct layout_tree *tree,
	const struct layout_tree *previous,
	size_t slack,
	int cached,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_lookup,
	layout_url_lookup url_lookup,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	int unskip)
{
	memset(tree, 0, sizeof(*tree));
	wb_arena_init(&tree->arena, 0);
	tree->text = text;
	tree->line_height_quirk = document->quirks != DOM_NO_QUIRKS;
	tree->font_scope = document->font_scope;
	tree->modal = dom_document_modal(document);
	tree->font_memo = wb_arena_zalloc(&tree->arena, LAYOUT_FONT_MEMO * sizeof(*tree->font_memo));
	tree->image_lookup = image_lookup;
	tree->url_lookup = url_lookup;
	tree->image_context = image_context;
	tree->document = document;
	tree->css = css;
	tree->transition = transition;
	tree->viewport_width = (layout_unit)width * LAYOUT_UNIT;
	tree->viewport_height = (layout_unit)height * LAYOUT_UNIT;
	tree->scroll_x = scroll_x;
	tree->scroll_y = scroll_y;
	tree->containing_height = tree->viewport_height;
	tree->containing_height_definite = 1;
	tree->serial = portable_atomic_add_fetch(&box_serial, 1, PORTABLE_RELAXED);
	tree->cached = cached || previous != NULL;
	tree->unskip = (unsigned char)unskip;
	tree->trace = layout_trace_enabled();
	tree->construct_profile = layout_profile_on();
	if (previous != NULL)
		(void)layout_reuse_open(tree, previous, slack);
	css_engine_set_viewport(css, (float)width / css_engine_base_zoom(css), (float)height / css_engine_base_zoom(css));
}

/*
 * Tells whether one of the outermost boxes, or the last child of one, reaches below the document as tall as its root's
 * box and the boxes out of the flow: measuring what the root scrolls over goes through every box, and most documents
 * hold all of theirs.
 */
static int
box_document_passed(
	const struct layout_tree *tree)
{
	const struct layout_box *looked[BOX_PASSED_LOOKED];
	const struct layout_box *box;
	const struct layout_box *child;
	size_t count;
	size_t index;

	/* The root first, then level by level what the boxes that cut nothing hold. */
	looked[0] = tree->root;
	count = 1;
	for (index = 0; index < count; index++) {
		box = looked[index];
		if (box_passes(box, tree->document_base))
			return 1;
		if (index != 0 && layout_clips(box))
			continue;
		if (box->last_child != NULL && box_passes(box->last_child, tree->document_base))
			return 1;
		for (child = box->first_child; child != NULL && count < BOX_PASSED_LOOKED; child = child->next)
			looked[count++] = child;
	}

	/* None does. */
	return 0;
}

/* Tells whether a block or a replaced box, or the last of its lines, ends below bottom. */
static int
box_passes(
	const struct layout_box *box,
	layout_unit bottom)
{
	const struct layout_line *line;
	layout_unit end;

	/* The pieces of a line are in the lines of their block. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK && box->kind != LAYOUT_REPLACED)
		return 0;

	/* Its border box. */
	end = box->abs_y + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (end > bottom)
		return 1;

	/* Its last line. */
	if (box->line_count == 0)
		return 0;
	line = &box->lines[box->line_count - 1];
	return box->abs_y + line->y + line->height > bottom;
}

/*
 * Makes the document as tall as what can be scrolled to: content reaches below a root or a body whose height is
 * written (height: 100%), and a box left out of the document's height, for lying before the side scrolled from, may
 * hold something still in view.
 */
static void
box_document_measure(
	struct layout_tree *tree)
{
	const struct layout_box *root;
	struct layout_scroll_extent extent;
	layout_unit bottom;

	/* At least what the boxes of the flow and those out of it take, which holds everything in most documents. */
	tree->document_height = tree->document_base;
	if (tree->before_start_bottom <= tree->document_base && !box_document_passed(tree))
		return;

	/* What the root scrolls over, which cuts and maps each box as it is painted, from the root's padding box down. */
	root = tree->root;
	layout_scroll_measure(root, 0, 0, &extent);
	bottom = root->y + root->border[CSS_TOP] + extent.height;

	/* A document scrolled from its bottom takes its height from the measure alone. */
	if (!extent.flip_y && bottom > tree->document_height)
		tree->document_height = bottom;
}

/*
 * Builds and lays out the box tree of a document for a viewport of width
 * by height pixels; image_lookup (with its context) finds the image of an
 * <img>, url_lookup the image a background names.
 */
static int
box_build_tree(
	struct layout_tree *tree,
	const struct layout_tree *previous,
	size_t slack,
	int cached,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_lookup,
	layout_url_lookup url_lookup,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	int unskip)
{
	struct dom_node *node;
	struct layout_box *root;
	struct layout_par par;
	layout_unit total;
	int64_t begun;
	int64_t built;
	int64_t first;
	int64_t absolute;
	int64_t second;
	int64_t finished;
	int error;

	/* Starts an empty tree for the viewport. */
	begun = layout_profile_now();
	layout_profile_build_begin();
	box_tree_open(tree, previous, slack, cached, css, text, document, image_lookup, url_lookup, image_context, width, height, scroll_x, scroll_y, transition, unskip);

	/*
	 * The rules of a shown view transition's names, given while no style is being computed (on this thread or ahead of it): the
	 * styles of its pseudo-elements and the look-up of their @keyframes read them.
	 */
	if (tree->transition != NULL && tree->transition->show) {
		error = css_engine_set_transition_rules(css, tree->transition->rules, tree->transition->rules_length);
		if (error != 0)
			return error;
	}

	/* The styles may be computed ahead of the walk that builds the boxes; without memory for it the walk computes them itself. */
	error = layout_ahead_open(css, document, LAYOUT_AHEAD_BUILD, image_lookup != NULL, unskip, &tree->ahead);
	if (error != 0)
		tree->ahead = NULL;
	layout_profile_construct_note(tree->serial, (int)layout_ahead_mode_of(tree->ahead));

	/* Builds the boxes of the root element. */
	for (node = document->node.first_child; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;

		/* The root element's box has no parent. */
		error = box_build_element(tree, css, (struct dom_element *)node, NULL, NULL, 0);
		if (error != 0) {
			layout_ahead_close(tree->ahead);
			tree->ahead = NULL;
			free(tree->counters);
			tree->counters = NULL;
			tree->counter_count = 0;
			tree->counter_capacity = 0;
			tree->counter_floor = 0;
			box_counter_reads_close(tree);
			return error;
		}
		break;
	}

	/* The counters are only in scope while the boxes are built. */
	free(tree->counters);
	tree->counters = NULL;
	tree->counter_count = 0;
	tree->counter_capacity = 0;
	tree->counter_floor = 0;
	tree->quote_depth = 0;
	box_counter_reads_close(tree);

	/* The styles are all given: the computing ahead is done, and tells what it did. */
	layout_ahead_close(tree->ahead);
	tree->ahead = NULL;

	/* A document without a rendered root has nothing to lay out. */
	root = tree->root;
	if (root == NULL)
		return 0;

	/* The text text-transform changes is measured and drawn transformed. */
	if (tree->transform_seen) {
		error = layout_text_transform(tree, root);
		if (error != 0)
			return error;
	}

	/* The text between bidirectional formatting characters goes into inline boxes of its own. */
	if (tree->bidi_controls_seen) {
		error = box_split_bidi(tree, root, 0);
		if (error != 0)
			return error;
	}

	/* An HTML root uses its body's writing mode and direction (its own computed ones still pass to its children). */
	error = box_root_flow(tree, root);
	if (error != 0)
		return error;

	/* The boxes of a vertical writing mode, and every box in one, have their styles made logical (logical.c). */
	if (tree->vertical_seen || root->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		box_mark_vertical(tree);

	/* The fonts of the text and the web faces its characters need are picked in the order of the tree before anything measures. */
	box_fonts_prepare(tree, previous);

	/* The items of the containers may be laid out on several threads until the boxes are placed (fork.c). */
	layout_par_open(&par, tree);

	/* Lays the root out in the viewport and makes every position absolute; the flex containers remember what they laid out while it is done. */
	layout_profile_layout_begin();
	built = layout_profile_now();
	tree->memo_epoch = tree->serial * 4 + 1;
	tree->memo_on = 1;
	error = layout_block(tree, root, tree->viewport_width);
	tree->memo_on = 0;
	first = layout_profile_now();
	wb_stats_add(WB_STAT_LAYOUT_MEMO_SAME_COUNT, (int64_t)tree->memo_same);
	wb_stats_add(WB_STAT_LAYOUT_MEMO_MEASURED_COUNT, (int64_t)tree->memo_measured);
	wb_stats_add(WB_STAT_LAYOUT_MEMO_STRETCH_COUNT, (int64_t)tree->memo_stretch);
	wb_stats_add(WB_STAT_LAYOUT_MEMO_LAID_COUNT, (int64_t)tree->memo_laid);
	tree->memo_same = 0;
	tree->memo_measured = 0;
	tree->memo_stretch = 0;
	tree->memo_laid = 0;
	if (error != 0) {
		layout_par_close(tree);
		layout_cuts_release(tree);
		return error;
	}
	root->x = root->margin[CSS_LEFT];
	root->y = root->margin[CSS_TOP];

	/* A vertical-rl root starts its blocks at the viewport's right edge. */
	if (root->style->writing_mode == CSS_WRITING_VERTICAL_RL)
		root->x = tree->viewport_width - root->margin[CSS_RIGHT] - root->border[CSS_RIGHT] -
		    root->padding[CSS_RIGHT] - root->width - root->padding[CSS_LEFT] - root->border[CSS_LEFT];
	layout_absolute(root, 0, 0);
	absolute = layout_profile_now();

	/* The document is as tall as the root's margin box. */
	total = root->margin[CSS_TOP] + root->border[CSS_TOP] + root->padding[CSS_TOP] + root->height +
	    root->padding[CSS_BOTTOM] + root->border[CSS_BOTTOM] + root->margin[CSS_BOTTOM];
	tree->document_height = total;

	/* The boxes out of the flow go to their containing blocks (the document grows to hold them); the flex containers remember what they lay out in this pass too, but not what the root's pass made. */
	tree->memo_epoch = tree->serial * 4 + 2;
	tree->memo_on = 1;
	error = layout_position(tree);
	tree->memo_on = 0;
	layout_par_close(tree);

	/* The words kept for the blocks are of this layout alone. */
	layout_cuts_release(tree);
	if (error == 0)
		layout_flex_memo_check(tree->root);
	second = layout_profile_now();
	wb_stats_add(WB_STAT_LAYOUT_MEMO_SAME_COUNT, (int64_t)tree->memo_same);
	wb_stats_add(WB_STAT_LAYOUT_MEMO_MEASURED_COUNT, (int64_t)tree->memo_measured);
	wb_stats_add(WB_STAT_LAYOUT_MEMO_STRETCH_COUNT, (int64_t)tree->memo_stretch);
	wb_stats_add(WB_STAT_LAYOUT_MEMO_LAID_COUNT, (int64_t)tree->memo_laid);
	tree->memo_same = 0;
	tree->memo_measured = 0;
	tree->memo_stretch = 0;
	tree->memo_laid = 0;
	if (error != 0)
		return error;

	/* The scrolled containers move their content. */
	error = layout_scroll_apply(tree);
	if (error != 0)
		return error;

	/* Sticky boxes sit where the page's scroll (as the page knows it) puts them. */
	error = layout_sticky_build(tree);
	if (error != 0)
		return error;

	/* The document holds what reaches below its root's box too. */
	tree->document_base = tree->document_height;
	box_document_measure(tree);

	/* What the walks after the layout look for, within each box made (a box taken keeps what it had). */
	box_within_combine(css, root, tree->serial, 0);

	/* How the time went by stage, and how much memory the tree took. */
	finished = layout_profile_now();
	wb_stats_add(WB_STAT_LAYOUT_BUILD_US, built - begun);
	wb_stats_add(WB_STAT_LAYOUT_PASS1_US, first - built);
	wb_stats_add(WB_STAT_LAYOUT_ABSOLUTE_US, absolute - first);
	wb_stats_add(WB_STAT_LAYOUT_PASS2_US, second - absolute);
	wb_stats_add(WB_STAT_LAYOUT_POST_US, finished - second);
	wb_stats_add(WB_STAT_LAYOUT_ARENA_BYTES, (int64_t)wb_arena_bytes(&tree->arena));
	layout_profile_build_end(tree, built - begun, first - built, absolute - first, second - absolute, finished - second);

	/* Succeeded: the tree is laid out. */
	return 0;
}

/*
 * Builds and lays out the box tree of a document as layout_build does, with
 * the boxes of the previous tree used as they are where nothing changed
 * (reuse.c): the new tree owns them afterwards, and the previous one has no
 * boxes.  The tree records what its blocks were laid out with when cached, or
 * when it has a previous tree, for the next tree to use.  After a failure that
 * came after boxes were taken the previous tree is not intact (the tree's
 * reuse_boxes says so); the tree does not own them then.
 */
int
layout_build_reusing(
	struct layout_tree *tree,
	struct layout_tree *previous,
	int cached,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_lookup,
	layout_url_lookup url_lookup,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	size_t slack)
{
	int error;

	/* The boxes the new tree takes leave the previous one, which must not give the painting order or the reaches it kept for them. */
	if (previous != NULL) {
		previous->stack_kept = 0;
		previous->hit_serial = 0;
	}

	/* The tree, then the index of the previous one goes. */
	error = box_build_tree(tree, previous, slack, cached, css, text, document, image_lookup, url_lookup, image_context, width, height, scroll_x, scroll_y, transition, 0);
	layout_reuse_close(tree);

	/* The boxes taken are the tree's own now, and so is their memory: what was counted for the previous tree goes. */
	if (error == 0 && previous != NULL && layout_reuse_adopt(tree, previous) != 0) {
		wb_stats_memory_add(WB_MEMORY_LAYOUT, -(int64_t)previous->stats_bytes);
		previous->stats_bytes = 0;
	}

	/* What the tree holds is counted (for a tree built and released, as for one that failed: layout_release gives it back). */
	tree->stats_bytes = wb_arena_bytes(&tree->arena);
	wb_stats_memory_add(WB_MEMORY_LAYOUT, (int64_t)tree->stats_bytes);
	return error;
}

/*
 * Builds and lays out the box tree of a document as layout_build does, with the content of the boxes whose
 * content-visibility is hidden made too, each such box laid out as a contained one: the tree answers what a script
 * asks of a node inside skipped content, and is not painted.
 */
int
layout_build_unskipped(
	struct layout_tree *tree,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_lookup,
	layout_url_lookup url_lookup,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition)
{
	int error;

	error = box_build_tree(tree, NULL, 0U, 0, css, text, document, image_lookup, url_lookup, image_context, width, height, scroll_x, scroll_y, transition, 1);
	layout_reuse_close(tree);
	tree->stats_bytes = wb_arena_bytes(&tree->arena);
	wb_stats_memory_add(WB_MEMORY_LAYOUT, (int64_t)tree->stats_bytes);
	return error;
}

/*
 * Builds and lays out the boxes that layout_build_unskipped would make for the content of one box of a laid out tree
 * whose content-visibility is hidden (holder: an element's box, or the box of a details element's ::details-content),
 * and only them: content-visibility hidden contains the content's size, layout and style, so the content is laid out
 * by holder's size alone.  The box that stands for holder is the tree's root, at holder's size and place, and its
 * parent is holder's (the one of a details element is a copy that holds only it); so what is asked of a box in it
 * goes up into the laid out tree, which is only read, and must stand as it is while the tree is kept.  Gives 1 in
 * *made when the tree has the content; 0 when it cannot be laid out apart from the rest of the document the way the
 * whole tree lays it out (the whole tree is made then), with nothing left.  Reports 0 or the error (nothing is left
 * then).
 */
int
layout_build_unskipped_within(
	struct layout_tree *tree,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_lookup,
	layout_url_lookup url_lookup,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_box *holder,
	int *made)
{
	int error;

	/* Only a box whose content the tree lays out alike apart from the rest. */
	*made = 0;
	memset(tree, 0, sizeof(*tree));
	if (!box_unskip_fits(holder))
		return 0;

	/* The tree, then the boxes; the counters are only in scope while they are built. */
	box_tree_open(tree, NULL, 0U, 0, css, text, document, image_lookup, url_lookup, image_context, width, height, scroll_x, scroll_y, NULL, 1);
	error = box_unskip_within(tree, css, holder, made);
	free(tree->counters);
	tree->counters = NULL;
	tree->counter_count = 0;
	tree->counter_capacity = 0;
	tree->counter_floor = 0;
	tree->quote_depth = 0;
	box_counter_reads_close(tree);
	if (error != 0 || !*made) {
		*made = 0;
		layout_release(tree);
		memset(tree, 0, sizeof(*tree));
		return error;
	}

	/* Succeeded: what the tree holds is counted (layout_release gives it back). */
	tree->stats_bytes = wb_arena_bytes(&tree->arena);
	wb_stats_memory_add(WB_MEMORY_LAYOUT, (int64_t)tree->stats_bytes);
	return 0;
}

/*
 * Combines again what every box of a tree holds for the walks after its
 * layout (layout_box.within), from the styles and the records its boxes and
 * elements have now.  Every node of the tree is alive.
 */
void
layout_within_refresh(
	struct css_engine *css,
	const struct layout_tree *tree)
{
	/* A tree without a rendered root has no boxes. */
	if (tree->root == NULL)
		return;
	box_within_combine(css, tree->root, tree->serial, 1);
}

/*
 * Marks a box whose style was changed in place, and every box above it, as not
 * known to the walks after a layout: they pass none of them by.
 */
void
layout_within_unknown(
	struct layout_box *box)
{
	/* The box, then its parents up to the root. */
	for (; box != NULL; box = box->parent)
		box->within |= LAYOUT_WITHIN_UNKNOWN;
}

/*
 * Tells whether the counters a box of the previous tree read would read the same in this build, where its element stands now:
 * the element's counters are set and a list's count is where the items left it, as when the box is taken, the values are
 * compared, and the counters are put back as they were.  Without memory the box is built again.
 */
int
layout_counter_reads_hold(
	struct layout_tree *tree,
	const struct dom_element *element,
	const struct layout_box *box,
	int depth)
{
	const struct layout_counter_read *read;
	struct layout_counter *saved;
	size_t count;
	uint32_t values;
	int list_value;
	int ordered;
	int holds;

	/* A box that read none. */
	if (box->counter_reads == NULL)
		return 1;

	/* Saves what setting the element's counters changes. */
	count = tree->counter_count;
	saved = NULL;
	if (count > 0) {
		saved = malloc(count * sizeof(*saved));
		if (saved == NULL)
			return 0;
		memcpy(saved, tree->counters, count * sizeof(*saved));
	}
	list_value = tree->list_value;
	ordered = tree->ordered_content;

	/* The counters as they are after the element. */
	box_counters_apply(tree, element, box->style, depth);
	box_list_end_give(tree, element, box, depth);
	box_counters_leave(tree, depth);

	/* Each name reads the same values. */
	holds = 1;
	for (read = box->counter_reads; read != NULL; read = read->next) {
		values = box_counter_values(tree, read->name);
		if (values != read->values)
			holds = 0;
	}

	/* Puts them back: the caller sets them again, whether it takes the box or builds it. */
	if (count > 0)
		memcpy(tree->counters, saved, count * sizeof(*saved));
	tree->counter_count = count;
	tree->list_value = list_value;
	tree->ordered_content = ordered;
	free(saved);

	/* Reports whether every name reads the same. */
	return holds;
}

/* Tells whether a length is a percentage, or a calculation with one: what it comes to depends on the containing block. */
static int
box_unskip_relative(
	const struct css_length *length)
{
	return length->unit == CSS_UNIT_PERCENT || length->unit == CSS_UNIT_CALC || css_length_relative(length);
}

/*
 * Tells whether layout_build_unskipped_within lays out the content of a box: a block of the horizontal writing mode
 * whose content-visibility is hidden, of an HTML element (or a details element's ::details-content), with a block's
 * content (no list item's marker, nothing of a table), cut by nothing, with no height its containing block gives, and
 * in no sticky or fixed box (the scroll moves those in the laid out tree, and holder with them).
 */
static int
box_unskip_fits(
	const struct layout_box *holder)
{
	const struct layout_box *from;
	const struct layout_box *up;
	int display;
	int depth;

	if (holder->kind != LAYOUT_BLOCK || holder->parent == NULL || holder->replaced || holder->split_of != NULL || layout_inline_split(holder) ||
	    holder->physical_style != NULL || !layout_box_skips(holder) || holder->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
	    holder->parent->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	display = holder->style->display;
	if (display != CSS_DISPLAY_BLOCK && display != CSS_DISPLAY_INLINE_BLOCK && display != CSS_DISPLAY_FLEX && display != CSS_DISPLAY_INLINE_FLEX &&
	    display != CSS_DISPLAY_GRID)
		return 0;
	if (box_unskip_relative(&holder->style->height) || box_unskip_relative(&holder->style->min_height) ||
	    box_unskip_relative(&holder->style->max_height))
		return 0;

	/* The element built: holder's own, or the details element whose content holder is (a box of its own, under another). */
	from = holder;
	if (holder->node == NULL) {
		from = holder->parent;
		if (!dom_element_is(from->node, DOM_NS_HTML, DOM_TAG_DETAILS) || from->kind != LAYOUT_BLOCK || from->parent == NULL ||
		    from->physical_style != NULL)
			return 0;
	}
	if (from->node == NULL || from->node->type != DOM_ELEMENT || ((const struct dom_element *)from->node)->ns != DOM_NS_HTML)
		return 0;
	for (up = holder, depth = 0; up != NULL; up = up->parent, depth++) {
		if (depth > LAYOUT_DEPTH_MAX || up->style->position == CSS_POSITION_STICKY || (up->out_of_flow && up->style->position == CSS_POSITION_FIXED))
			return 0;
	}

	/* Succeeded: the content is laid out apart. */
	return 1;
}

/*
 * Makes a box of a tree that stands for a box of another tree above the ones built (box_unskip_within): it has the
 * other box's style, as a copy of its own, and is not laid out.
 */
static struct layout_box *
box_unskip_stub(
	struct layout_tree *tree,
	const struct css_style *style)
{
	struct layout_box *stub;
	struct css_style *own;

	stub = wb_arena_zalloc(&tree->arena, sizeof(*stub));
	own = wb_arena_alloc(&tree->arena, sizeof(*own));
	if (stub == NULL || own == NULL)
		return NULL;
	*own = *style;
	stub->kind = LAYOUT_BLOCK;
	stub->own_style = own;
	stub->style = own;
	stub->writable = LAYOUT_WRITABLE_NO;
	stub->born = tree->serial;
	stub->within = LAYOUT_WITHIN_UNKNOWN;
	return stub;
}

/*
 * Tells whether a box and the boxes under it are laid out alike apart from the rest of the document: none is placed by
 * an anchor or by position-area, none is in the top layer, and none is sticky.
 */
static int
box_unskip_apart(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	if (layout_in_top_layer(box) || box->style->position == CSS_POSITION_STICKY)
		return 0;
	if (box->out_of_flow && (layout_anchor_wanted(box) || box->style->position_anchor != NULL || box->style->position_area >= 0 ||
	    box->style->position_try != NULL))
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!box_unskip_apart(child, depth + 1))
			return 0;
	}
	return 1;
}

/*
 * Computes the styles of the elements above an element in the flat tree, from the root element down, each inherited by
 * the next as the build gives them (the change a button makes included): the last in *out (the caller frees it); its
 * depth (the number of elements above) in *depth.  Gives NULL in *out when one of them is not an HTML element, or
 * when there are more than the build makes boxes for.  Reports 0 or the error.
 */
static int
box_unskip_above(
	struct css_engine *css,
	struct dom_element *element,
	struct css_style **out,
	int *depth)
{
	struct dom_element **chain;
	struct css_style *styles[2];
	const struct css_style *parent;
	struct dom_node *walk;
	int count;
	int index;
	int error;

	/* The elements above, the root element last. */
	*out = NULL;
	*depth = 0;
	chain = malloc((LAYOUT_DEPTH_MAX + 1) * sizeof(*chain));
	if (chain == NULL)
		return ENOMEM;
	count = 0;
	for (walk = dom_flat_parent(&element->node); walk != NULL && walk->type == DOM_ELEMENT; walk = dom_flat_parent(walk)) {
		if (count > LAYOUT_DEPTH_MAX || ((struct dom_element *)walk)->ns != DOM_NS_HTML) {
			free(chain);
			return 0;
		}
		chain[count++] = (struct dom_element *)walk;
	}
	if (walk == NULL || walk->type != DOM_DOCUMENT || count == 0) {
		free(chain);
		return 0;
	}

	/* Their styles, down to the last. */
	styles[0] = malloc(sizeof(*styles[0]));
	styles[1] = malloc(sizeof(*styles[1]));
	error = styles[0] == NULL || styles[1] == NULL ? ENOMEM : 0;
	parent = NULL;
	for (index = count - 1; index >= 0 && error == 0; index--) {
		error = css_engine_compute(css, chain[index], parent, styles[index & 1]);
		if (error == 0)
			layout_button_style(chain[index], styles[index & 1]);
		parent = styles[index & 1];
	}
	free(chain);
	if (error != 0) {
		free(styles[0]);
		free(styles[1]);
		return error;
	}

	/* Succeeded: the last one is the element's parent's. */
	*out = styles[0];
	free(styles[1]);
	*depth = count;
	return 0;
}

/*
 * Builds and lays out the boxes of layout_build_unskipped_within into an opened tree: the element's (holder's, or the
 * details element's) under a box that stands for the one above it, then the box that stands for holder, laid out alone
 * at holder's size and placed where holder is.  Gives 0 in *made when what came out is not what the whole tree would
 * have (a size the containing block gives, counters or quotes the document before it sets, a writing mode of its
 * own, an anchor or a sticky box); reports 0 or the error.
 */
static int
box_unskip_within(
	struct layout_tree *tree,
	struct css_engine *css,
	const struct layout_box *holder,
	int *made)
{
	struct css_length saved_width;
	struct css_length saved_min_width;
	struct css_length saved_max_width;
	struct css_length saved_margin[4];
	struct css_style *above;
	struct css_style *written;
	const struct layout_box *from;
	struct layout_box *stub;
	struct layout_box *frame;
	struct layout_box *built;
	struct layout_box *root;
	struct layout_box *shadow;
	struct layout_box *child;
	struct dom_element *element;
	layout_unit frame_width;
	layout_unit dx;
	layout_unit dy;
	int saved_position;
	int saved_float;
	int out_of_flow;
	int floating;
	int atomic;
	int depth;
	int side;
	int error;

	/* The element, and the styles it inherits. */
	*made = 0;
	from = holder->node != NULL ? holder : holder->parent;
	element = (struct dom_element *)from->node;
	error = box_unskip_above(css, element, &above, &depth);
	if (error != 0 || above == NULL)
		return error;

	/* Its boxes, under one that stands for its box's parent (a flex or grid container makes it an item). */
	stub = box_unskip_stub(tree, from->parent->style);
	error = stub == NULL ? ENOMEM : box_build_element(tree, css, element, above, stub, depth);
	free(above);
	if (error != 0)
		return error;
	built = NULL;
	for (child = stub->first_child; child != NULL; child = child->next) {
		if (child->node == &element->node)
			built = child;
	}
	if (built == NULL)
		return 0;

	/* The box that stands for holder: the element's, or the box of its ::details-content. */
	root = built;
	if (holder->node == NULL) {
		root = NULL;
		for (child = built->first_child; child != NULL; child = child->next) {
			if (child->node == NULL && child->style->content_visibility == 2)
				root = child;
		}
	}
	if (root == NULL || root->kind != LAYOUT_BLOCK || root->style->display != holder->style->display)
		return 0;

	/* What the whole tree lays out otherwise: what counters and quotes before it give, a writing mode, an anchor, a sticky box. */
	if (tree->ordered_content || tree->counter_read || tree->vertical_seen || !box_unskip_apart(root, 0))
		return 0;

	/* It is the root, under a box that stands for holder's parent while it is laid out (nothing the layout writes is outside the tree). */
	frame = stub;
	if (root != built) {
		frame = box_unskip_stub(tree, holder->parent->style);
		if (frame == NULL)
			return ENOMEM;
	}
	root->parent = frame;
	root->next = NULL;
	frame->first_child = root;
	frame->last_child = root;
	tree->root = root;

	/* The text text-transform changes, then its bidirectional controls, then the fonts, as box_build_tree does. */
	if (tree->transform_seen) {
		error = layout_text_transform(tree, root);
		if (error != 0)
			return error;
	}
	if (tree->bidi_controls_seen) {
		error = box_split_bidi(tree, root, 0);
		if (error != 0)
			return error;
	}
	box_fonts_prepare(tree, NULL);

	/*
	 * Laid out as a block in the flow that fills holder's border box: no margins, an auto width and no limits on it,
	 * neither out of the flow nor floated nor atomic (what holder's place and size came from in the laid out tree).
	 */
	root->writable = LAYOUT_WRITABLE_YES;
	written = layout_style_w(tree, root);
	if (written == NULL)
		return ENOMEM;
	saved_width = written->width;
	saved_min_width = written->min_width;
	saved_max_width = written->max_width;
	for (side = 0; side < 4; side++)
		saved_margin[side] = written->margin[side];
	saved_position = written->position;
	saved_float = written->float_side;
	out_of_flow = root->out_of_flow;
	floating = root->floating;
	atomic = root->atomic;
	written->width.value = 0;
	written->width.unit = CSS_UNIT_AUTO;
	written->width.offset = 0;
	written->min_width = written->width;
	written->max_width = written->width;
	written->max_width.unit = CSS_UNIT_NONE;
	for (side = 0; side < 4; side++) {
		written->margin[side].value = 0;
		written->margin[side].unit = CSS_UNIT_PX;
		written->margin[side].offset = 0;
	}
	written->position = CSS_POSITION_STATIC;
	written->float_side = CSS_FLOAT_NONE;
	root->out_of_flow = 0;
	root->floating = CSS_FLOAT_NONE;
	root->atomic = 0;
	frame_width = holder->border[CSS_LEFT] + holder->padding[CSS_LEFT] + holder->width + holder->padding[CSS_RIGHT] + holder->border[CSS_RIGHT];
	tree->memo_epoch = tree->serial * 4 + 1;
	tree->memo_on = 1;
	error = layout_block(tree, root, frame_width);
	tree->memo_on = 0;
	layout_cuts_release(tree);
	if (error != 0)
		return error;

	/* The size must be holder's (one a flex or grid container stretched, or a percentage of a padding, is not). */
	if (root->width != holder->width || root->height != holder->height)
		return 0;
	for (side = 0; side < 4; side++) {
		if (root->border[side] != holder->border[side] || root->padding[side] != holder->padding[side])
			return 0;
	}

	/* Where holder is: its relative offset is in holder's place, and its transform's translation moves the root as it moved holder. */
	dx = 0;
	dy = 0;
	box_transform_offset(root, root->x, root->y, &dx, &dy);
	root->x = 0;
	root->y = 0;
	layout_absolute(root, holder->x - dx, holder->y - dy);
	tree->document_height = holder->y + holder->border[CSS_TOP] + holder->padding[CSS_TOP] + holder->height + holder->padding[CSS_BOTTOM] +
	    holder->border[CSS_BOTTOM];

	/* The boxes out of the flow (holder contains them), the scrolled containers, the scales and the sticky boxes (none), as box_build_tree does. */
	tree->memo_epoch = tree->serial * 4 + 2;
	tree->memo_on = 1;
	error = layout_position(tree);
	tree->memo_on = 0;
	layout_cuts_release(tree);
	if (error != 0)
		return error;
	layout_flex_memo_check(root);
	error = layout_scroll_apply(tree);
	if (error != 0)
		return error;
	error = layout_sticky_build(tree);
	if (error != 0)
		return error;
	if (tree->sticky_count != 0)
		return 0;

	/* The root has holder's style and margins again, and holder's parent: a details element's is a copy that holds only it. */
	written->width = saved_width;
	written->min_width = saved_min_width;
	written->max_width = saved_max_width;
	for (side = 0; side < 4; side++) {
		written->margin[side] = saved_margin[side];
		root->margin[side] = holder->margin[side];
	}
	written->position = saved_position;
	written->float_side = saved_float;
	root->out_of_flow = out_of_flow;
	root->floating = floating;
	root->atomic = atomic;
	if (root == built) {
		root->parent = holder->parent;
	} else {
		shadow = wb_arena_alloc(&tree->arena, sizeof(*shadow));
		if (shadow == NULL)
			return ENOMEM;
		*shadow = *holder->parent;
		shadow->cuts = NULL;
		shadow->cut_serial = 0;
		shadow->next = NULL;
		shadow->first_child = root;
		shadow->last_child = root;
		shadow->lines = NULL;
		shadow->line_count = 0;
		shadow->children_inline = 0;
		root->parent = shadow;
	}

	/* Succeeded: the tree has holder's content. */
	*made = 1;
	return 0;
}

/*
 * Builds and lays out the box tree of a document for a viewport of width
 * by height pixels, whole.
 */
int
layout_build(
	struct layout_tree *tree,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_lookup,
	layout_url_lookup url_lookup,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition)
{
	return layout_build_reusing(tree, NULL, 0, css, text, document, image_lookup, url_lookup, image_context, width, height, scroll_x, scroll_y, transition, 0U);
}

/*
 * Counts the boxes of a tree (walked from the root without recursion).
 */
size_t
layout_box_count(
	const struct layout_tree *tree)
{
	const struct layout_box *box;
	size_t count;

	/* Walks each box, down first, then across, then up to the next of an ancestor. */
	count = 0;
	box = tree->root;
	while (box != NULL) {
		count++;
		if (box->first_child != NULL) {
			box = box->first_child;
			continue;
		}
		while (box != tree->root && box->next == NULL)
			box = box->parent;
		if (box == tree->root)
			break;
		box = box->next;
	}

	/* Succeeded: the boxes counted. */
	return count;
}

/*
 * Frees a layout tree.
 */
void
layout_release(
	struct layout_tree *tree)
{
	/* The words kept for blocks are apart from the arena, and end before the boxes that hold them. */
	layout_cuts_release(tree);

	/* The texts the selection painted. */
	wb_vector_release(&tree->selection_texts);

	/* Everything lives in the arena, and the bytes counted for it go. */
	wb_stats_memory_add(WB_MEMORY_LAYOUT, -(int64_t)tree->stats_bytes);
	tree->stats_bytes = 0;
	wb_arena_release(&tree->arena);
	tree->shared_styles = NULL;
	tree->shared_style_count = 0;
	tree->shared_style_room = 0;
	tree->root = NULL;
	tree->font_memo = NULL;
	tree->stack_turns = NULL;
	tree->stack_count = 0;
	tree->stack_room = 0;
	tree->stack_kept = 0;
	tree->hit_serial = 0;
}

/* Reads whether a style written late stops the process, once. */
static void
box_late_abort_read(
	void *argument)
{
	const char *value;

	UNUSED_PARAMETER(argument);
	value = getenv("BROWSER_LAYOUT_LATE_ABORT");
	box_late_abort = value != NULL && strcmp(value, "1") == 0;
}

/*
 * Records a write to the style of a box that was not found to be written when it was made: counted once a box,
 * and the process stops when BROWSER_LAYOUT_LATE_ABORT is 1 in the environment.
 */
void
layout_style_late(
	struct layout_box *box)
{
	wb_stats_add(WB_STAT_LAYOUT_STYLES_LATE_COUNT, 1);
	box->writable = LAYOUT_WRITABLE_LATE;
	wb_once_run(&box_late_abort_once, box_late_abort_read, NULL);
	if (box_late_abort) {
		fprintf(stderr, "layout: a box's style is written that was not found to be written (kind %d)\n", box->kind);
		abort();
	}
}

/*
 * Converts pixels to layout units, rounding to the nearest unit.
 */
layout_unit
layout_from_px(
	float px)
{
	float units;
	float limit;

	/* Scales finite pixels without casting NaN or infinity to an integer. */
	units = px * (float)LAYOUT_UNIT;
	if (units != units)
		return 0;
	limit = (float)LAYOUT_LENGTH_MAX;
	if (units >= limit)
		return LAYOUT_LENGTH_MAX;
	if (units <= -limit)
		return -LAYOUT_LENGTH_MAX;

	/* Rounds ordinary values away from zero at the half. */
	if (units < 0)
		return (layout_unit)(units - 0.5f);

	/* Positive and zero values. */
	return (layout_unit)(units + 0.5f);
}

/*
 * Turns a place in pixels (a scroll, or an edge of what was laid out) into layout units.  It goes as far as a document
 * of many boxes does, past the longest length, and is never an endless one.
 */
layout_unit
layout_place_from_px(
	float px)
{
	float units;
	float limit;

	/* No number is the origin, and neither infinity nor what does not fit is cast. */
	units = px * (float)LAYOUT_UNIT;
	if (units != units)
		return 0;
	limit = (float)LAYOUT_PLACE_MAX;
	if (units >= limit)
		return LAYOUT_PLACE_MAX;
	if (units <= -limit)
		return -LAYOUT_PLACE_MAX;

	/* Rounds away from zero at the half. */
	if (units < 0)
		return (layout_unit)(units - 0.5f);

	/* A place at the origin or after it. */
	return (layout_unit)(units + 0.5f);
}

/*
 * Takes a number of layout units a calculation in floats gave, truncated: no number is 0, and one past what a length
 * can be is an endless one.
 */
layout_unit
layout_from_units(
	float units)
{
	/* Neither a NaN nor what does not fit is cast. */
	if (units != units)
		return 0;
	if (units >= (float)LAYOUT_LENGTH_MAX)
		return LAYOUT_LENGTH_MAX;
	if (units <= -(float)LAYOUT_LENGTH_MAX)
		return -LAYOUT_LENGTH_MAX;

	/* The whole units. */
	return (layout_unit)units;
}

/*
 * Converts layout units to pixels.
 */
float
layout_to_px(
	layout_unit value)
{
	/* An endless length is told as the pixels that stand for one. */
	if (value == LAYOUT_LENGTH_MAX)
		return LAYOUT_ENDLESS_PX;
	if (value == -LAYOUT_LENGTH_MAX)
		return -LAYOUT_ENDLESS_PX;

	/* Divides by the units in a pixel. */
	return (float)value / (float)LAYOUT_UNIT;
}

/*
 * Resolves a percentage of a whole in layout units, with the pixels a
 * calculation adds, saturating where the result does not fit.
 */
layout_unit
layout_percent(
	layout_unit whole,
	float percent,
	float offset)
{
	float units;
	float limit;
	int64_t sum;

	/* Takes the share in units, truncated, while it fits. */
	units = (float)whole * percent / 100.0f;
	limit = (float)LAYOUT_LENGTH_MAX;
	if (units != units || units >= limit || units <= -limit)
		return layout_from_px(layout_to_px(whole) * percent / 100.0f + offset);

	/* Adds the rounded pixels without overflowing. */
	sum = (int64_t)(layout_unit)units + (int64_t)layout_from_px(offset);
	if (sum > LAYOUT_LENGTH_MAX)
		return LAYOUT_LENGTH_MAX;
	if (sum < -LAYOUT_LENGTH_MAX)
		return -LAYOUT_LENGTH_MAX;
	return (layout_unit)sum;
}

/*
 * Resolves a computed length against a whole in layout units: a percentage with the pixels a calculation adds, or a kept
 * calculation (min(), max() or clamp() with a percentage).
 *
 * A negative whole is none known: a kept calculation is then what it is with its percentage taken as zero.  A unit that is
 * not a length gives 0.
 */
layout_unit
layout_length_percent(
	layout_unit whole,
	const struct css_length *length)
{
	float pixels;

	/* A percentage with its pixels. */
	if (length->unit == CSS_UNIT_PERCENT)
		return layout_percent(whole, length->value, length->offset);

	/* A mix of a transition: with no whole known, the percentages taken as zero. */
	if (length->unit == CSS_UNIT_CALC_MIX)
		return layout_from_px(css_calc_kept_mix_at((uint32_t)length->value, length->offset, whole < 0 ? 0.0f : layout_to_px(whole)));

	/* Not a length that is measured against a whole. */
	if (length->unit != CSS_UNIT_CALC)
		return 0;

	/* With no whole known, a kept calculation is what the cascade left of it with the percentage taken as zero. */
	if (whole < 0)
		return layout_from_px(length->offset);

	/* The calculation against the whole; layout_from_px saturates what does not fit. */
	pixels = css_calc_kept_at((uint32_t)length->value, layout_to_px(whole));
	return layout_from_px(pixels);
}

/*
 * Turns positions relative to the parent's content box into absolute ones
 * for a box placed at x and y (its parent's content origin) and its
 * descendants: a relatively positioned box moves by its offsets, and a
 * box out of the flow gets its absolute static position (it is placed
 * later).
 */
void
layout_absolute(
	struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	struct layout_box *child;
	layout_unit content_x;
	layout_unit content_y;
	struct box_static_walk walk;
	layout_unit dx;
	layout_unit dy;

	/* A block that kept what it was laid out with has its content moved to where it is. */
	if (box->reuse_skipped) {
		box_relative_offset(box, &dx, &dy);
		box_relative_insets(box, box->parent);
		box->transform_dx = 0;
		box->transform_dy = 0;
		box_transform_offset(box, box->x + x + dx, box->y + y + dy, &box->transform_dx, &box->transform_dy);
		layout_reuse_shift(box, x + dx + box->transform_dx, y + dy + box->transform_dy);
		return;
	}

	/* The box's border box moves by the parent's content origin, and by its offsets when it is relative. */
	box_relative_offset(box, &dx, &dy);
	box_relative_insets(box, box->parent);
	box->transform_dx = 0;
	box->transform_dy = 0;
	box_transform_offset(box, box->x + x + dx, box->y + y + dy, &box->transform_dx, &box->transform_dy);
	box->x += x + dx + box->transform_dx;
	box->y += y + dy + box->transform_dy;

	/* Its children are relative to its content box. */
	content_x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	content_y = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
	box->abs_x = content_x;
	box->abs_y = content_y;

	/* The lines are relative to the block; boxes out of the flow among them start at its content's top. */
	if (box->children_inline && !(box->line_count == 0 && box->physical_style == NULL && box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)) {
		box_inline_relative(box);
		walk.breaks = 0;
		walk.before = NULL;
		walk.solid = NULL;
		walk.line = 0;
		box_static_inline(box, box, content_x, content_y, &walk);
		return;
	}

	/* A block child moves with the box; one out of the flow only learns where its static position is. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->static_x += content_x;
			child->static_y += content_y;
			child->cb_left += content_x;
			child->cb_right += content_x;
			child->cb_top += content_y;
			child->cb_bottom += content_y;
			continue;
		}

		/* A child in the flow. */
		layout_absolute(child, content_x, content_y);
	}
}

/*
 * Tells whether a box is positioned for the painting order: relative,
 * absolute or fixed (sticky is laid out as static in this pass).
 */
int
layout_is_positioned(
	const struct layout_box *box)
{
	/* Only blocks are painted as positioned boxes. */
	if (box->kind != LAYOUT_BLOCK)
		return 0;

	/* The three positioned schemes. */
	if (box->style->position == CSS_POSITION_RELATIVE)
		return 1;
	if (box->style->position == CSS_POSITION_ABSOLUTE)
		return 1;
	if (box->style->position == CSS_POSITION_FIXED)
		return 1;
	if (box->style->position == CSS_POSITION_STICKY)
		return 1;

	/* Static boxes. */
	return 0;
}

/*
 * Tells whether a box and what is in it are neither painted nor hit: hidden
 * with its anchor, or turned away with its backface hidden.  A side is
 * turned away by its own transform and by those of the boxes above it that
 * keep the depth of their children (preserve-3d), up to the first one that
 * does not: the whole chain's matrix says which side shows.
 * https://drafts.csswg.org/css-transforms-2/#backface-visibility-property
 */
int
layout_box_unseen(
	const struct layout_box *box)
{
	const struct layout_box *root;
	int facing;

	/* position-visibility hides it. */
	if (box->anchor_hidden)
		return 1;

	/* Most boxes show whatever side faces the viewer. */
	if (!box->style->backface_hidden)
		return 0;

	/* Only a box that takes a transform has a side. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_REPLACED)
		return 0;

	/* Its own turn, or the turn of the chain of the boxes that keep its depth. */
	root = layout_map_root(box);
	if (root == box)
		facing = css_transform_facing(box->style);
	else
		facing = box_chain_facing(box, root);

	/* A side turned away shows nothing. */
	return facing < 0;
}

/* Tells whether a box is the containing block of the boxes out of the flow inside it: a positioned box (an inline one too) or one with a transform. */
int
layout_contains_absolute(
	const struct layout_box *box)
{
	/* An inline box that is positioned, or whose will-change names position. */
	if (box->kind == LAYOUT_INLINE &&
	    (box->style->position != CSS_POSITION_STATIC || (box->style->will_change_contains & CSS_WILL_CHANGE_ABSOLUTE) != 0))
		return 1;

	/* A block whose will-change names position contains them as if it were positioned. */
	if (box->kind == LAYOUT_BLOCK && (box->style->will_change_contains & CSS_WILL_CHANGE_ABSOLUTE) != 0)
		return 1;

	/* Positioned, or transformed, or an svg with the boxes of its foreignObject elements under it. */
	return layout_is_positioned(box) || layout_contains_fixed(box) || box->svg_foreign;
}

/*
 * Tells whether layout and paint containment apply to a box: not to an inline box that is not atomic, nor to a table's
 * row or row group (one that floats, is out of the flow or is a flex or grid item is made a block).
 * https://drafts.csswg.org/css-contain-2/#containment-layout
 */
static int
box_containment_applies(
	const struct layout_box *box)
{
	int display;

	if (box->kind == LAYOUT_INLINE)
		return 0;
	if (box->style->display != CSS_DISPLAY_TABLE_ROW && box->style->display != CSS_DISPLAY_TABLE_ROW_GROUP)
		return 1;
	if (box->out_of_flow || box->floating != CSS_FLOAT_NONE || box->parent == NULL)
		return 1;
	display = box->parent->style->display;
	return display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX || display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID;
}

/* Tells whether a box is the containing block of the fixed boxes inside it: a block with a transform, a filter, layout or paint containment (css_style_contains_fixed), an inline box with a filter or will-change naming one. */
int
layout_contains_fixed(
	const struct layout_box *box)
{
	/* Transforms and containment do not apply to an inline box: only a filter or a backdrop filter makes one. */
	if (box->kind == LAYOUT_INLINE) {
		if (box->style->filter_count != 0 ||
		    box->style->backdrop_filter_count != 0 ||
		    (box->style->will_change_contains & CSS_WILL_CHANGE_FILTER) != 0)
			return 1;
		return 0;
	}

	/* A block whose style makes one (the root's filter does not), containment only where it applies. */
	return box->kind == LAYOUT_BLOCK && css_style_contains_fixed(box->style, box->parent == NULL, box_containment_applies(box));
}

/* Tells whether a box is fixed to the viewport: a fixed box out of the flow that no ancestor contains (it stays where the viewport is as the page scrolls). */
int
layout_fixed_to_viewport(
	const struct layout_box *box)
{
	const struct layout_box *up;

	/* Only a fixed box out of the flow. */
	if (!box->out_of_flow || box->style->position != CSS_POSITION_FIXED)
		return 0;

	/* An ancestor that contains it holds it in the page instead. */
	for (up = layout_above(box); up != NULL; up = layout_above(up)) {
		if (layout_contains_fixed(up))
			return 0;
	}
	return 1;
}

/*
 * Tells whether a box out of the flow is wholly before the side a horizontal
 * document scrolls from: nothing scrolls to it, so it makes the document no
 * taller unless a descendant or transform brings it back into view.
 */
int
layout_before_scroll_start(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	layout_unit reach;

	/* A vertical document's sides are left as they are. */
	if (tree->root->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* How far the box reaches past the side scrolled from (a right-to-left document's is the viewport's right one). */
	reach = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	if (tree->root->style->direction == CSS_DIRECTION_RTL)
		reach = tree->viewport_width - box->x;
	if (reach <= 0)
		return 1;

	/* Succeeded: some of it can be scrolled to. */
	return 0;
}

/*
 * Tells whether a box is in the top layer (an open popover, a modal dialog, one a transition of overlay keeps there, or the
 * ::backdrop of one): it is stacked above everything in the page, whatever its z-index.
 * https://drafts.csswg.org/css-position-4/#top-layer
 */
int
layout_in_top_layer(
	const struct layout_box *box)
{
	return box->style->overlay != 0;
}

/*
 * Gives the box whose place, clips, transforms and opacity reach a box: its parent, or NULL for one in the top layer, which
 * is placed and painted as if the viewport held it (what is inside it still has it above).
 * https://drafts.csswg.org/css-position-4/#top-styling
 */
struct layout_box *
layout_above(
	const struct layout_box *box)
{
	int top;

	/* One in the top layer has no box above it. */
	top = layout_in_top_layer(box);
	if (top)
		return NULL;

	/* Any other box is held by its parent. */
	return box->parent;
}

/*
 * Tells whether an integer z-index applies to a box: it is positioned, or
 * it is an in-flow flex or grid item.  One in the top layer stacks as if it had one, whatever its z-index.
 * https://drafts.csswg.org/css-flexbox-1/#painting
 * https://drafts.csswg.org/css-grid-2/#z-order
 */
int
layout_z_index_applies(
	const struct layout_box *box)
{
	int display;

	/* An automatic z-index applies to nothing (but the top layer's boxes make stacking contexts). */
	if (box->style->z_index_auto && !layout_in_top_layer(box))
		return 0;

	/* Positioned boxes, an inline replaced box and a relatively or stickily positioned inline box among them. */
	if (layout_is_positioned(box) || box_positioned_inline(box))
		return 1;

	/* An in-flow flex or grid item of a block under the root. */
	if (box->kind != LAYOUT_BLOCK || box->parent == NULL || box->out_of_flow)
		return 0;
	display = box->parent->style->display;
	return display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID;
}

/*
 * Gives the linear part of the matrix the transform properties make (it does not depend on the box's size) and
 * reports whether it is not the identity (beyond the rounding of a turn by a whole turn).
 */
static int
box_linear_part(
	const struct layout_box *box,
	const struct css_style *style,
	struct css_matrix *matrix)
{
	const struct css_matrix *offset;

	offset = box != NULL && box->motion != NULL && box->motion->set ? &box->motion->matrix : NULL;

	/* Most styles have no transform at all, and their matrix is the identity (asked of many boxes for a point). */
	if (style->transform_op_count == 0 && style->transform_own == 0 && offset == NULL) {
		css_matrix_identity(matrix);
		return 0;
	}

	/* The linear part of the transform there is. */
	css_transform_own_matrix_moved(style, 0.0f, 0.0f, offset, matrix);
	return fabsf(matrix->a - 1.0f) >= 1e-5f || fabsf(matrix->d - 1.0f) >= 1e-5f || fabsf(matrix->b) >= 1e-5f || fabsf(matrix->c) >= 1e-5f;
}

/*
 * Finds the box a box's map leads to the parent's plane of: the box itself, or
 * the topmost box of the preserve-3d elements it stands in (anonymous boxes
 * have no style of their own to say, and the root element's box is not
 * counted).
 */
const struct layout_box *
layout_map_root(
	const struct layout_box *box)
{
	const struct layout_box *root;
	const struct layout_box *up;
	int preserves;

	/* Each element above that keeps the depth of its children; an inline box takes no transform. */
	root = box;
	for (up = layout_above(box); up != NULL && up->parent != NULL; up = layout_above(up)) {
		if (!up->node_element)
			continue;
		if (up->kind == LAYOUT_INLINE)
			break;
		preserves = css_style_preserves_3d(up->style);
		if (!preserves)
			break;
		root = up;
	}

	/* Succeeded: the box's chain starts there. */
	return root;
}

/*
 * Tells whether a box is a plane of its own in a 3D rendering context: a
 * transformed block or replaced box inside an element that keeps the depth of
 * its children.
 */
int
layout_box_in_3d(
	const struct layout_box *box)
{
	const struct layout_box *root;
	int transformed;

	/* Only a box that takes a transform. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_REPLACED)
		return 0;
	transformed = box_transformed(box);
	if (!transformed)
		return 0;

	/* Whether an element above keeps its depth. */
	root = layout_map_root(box);
	if (root == box)
		return 0;

	/* Succeeded: the box is a plane of its own. */
	return 1;
}

/*
 * Gives the box whose maps go on from a box: its parent, or for a plane of a 3D
 * rendering context the box above the context, as the plane's own map carries
 * it to that box's plane.
 */
struct layout_box *
layout_map_above(
	const struct layout_box *box)
{
	int in_3d;

	/* A plane of its own goes on above its chain. */
	in_3d = layout_box_in_3d(box);
	if (in_3d)
		return layout_above(layout_map_root(box));

	/* Any other box by its parent. */
	return layout_above(box);
}

/*
 * How far the middle of a box's border box is toward the viewer (CSS pixels),
 * in the space of its map's root.
 */
float
layout_map_depth(
	const struct layout_box *box)
{
	const struct layout_box *root;
	double m[16];
	double moved_x;
	double moved_y;
	double x;
	double y;
	layout_unit width;
	layout_unit height;

	/* The chain's matrix, and the middle before the moves the layout made of the chain. */
	root = layout_map_root(box);
	box_chain_matrix(box, root, 1, m, &moved_x, &moved_y);
	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	x = (double)layout_to_px(box->x) + (double)layout_to_px(width) / 2.0 - moved_x;
	y = (double)layout_to_px(box->y) + (double)layout_to_px(height) / 2.0 - moved_y;

	/* The z row of the point on the plane z = 0. */
	return (float)(m[2] * x + m[6] * y + m[14]);
}

/*
 * Reports the map the painting applies to what is painted for a box and
 * inside it (its transform about its transform-origin in the document, seen
 * through the perspective of its parent): a block or a replaced piece of a
 * line whose map is not the identity; 0 when the painting maps nothing.  For a
 * plane of a 3D rendering context the map is that of the whole chain, to the
 * plane above the context (layout_map_above).
 */
int
layout_paint_map(
	const struct layout_box *box,
	struct layout_paint_map *out)
{
	const struct layout_box *root;
	int transformed;

	/* Most boxes have no transform at all. */
	transformed = box_transformed(box);
	if (!transformed)
		return 0;

	/* Succeeded: the map through the box's chain. */
	root = layout_map_root(box);
	return box_map(box, root, out);
}

/*
 * Reports the map of a box's own transform to its parent's plane, leaving out
 * the chain of a 3D rendering context: what a box covers in its parent's
 * scrolled area.
 */
int
layout_paint_map_own(
	const struct layout_box *box,
	struct layout_paint_map *out)
{
	int transformed;

	/* Most boxes have no transform at all. */
	transformed = box_transformed(box);
	if (!transformed)
		return 0;

	/* Succeeded: the box's own map. */
	return box_map(box, box, out);
}

/* Tells whether a box has a transform: a function, an individual property or a motion path's. */
static int
box_transformed(
	const struct layout_box *box)
{
	/* The properties' transforms, then a motion path's. */
	if (box->style->transform_op_count != 0 || box->style->transform_own != 0)
		return 1;
	if (box->motion != NULL && box->motion->set)
		return 1;
	return 0;
}

/* The map of a box with a transform, through the chain from root down to it (root is the box: its own alone). */
static int
box_map(
	const struct layout_box *box,
	const struct layout_box *root,
	struct layout_paint_map *out)
{
	const struct layout_box *viewer;
	struct css_matrix matrix;
	int linear;
	int divides;

	/* A block, or a replaced piece of a line (which has its place too). */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK && box->kind != LAYOUT_REPLACED)
		return 0;

	/* What makes depth matter: a chain, the parent's perspective, or a division of the transform's own. */
	viewer = box_perspective(box);
	divides = css_transform_divides(box->style);

	/* Without depth, only a linear part is painted. */
	linear = 0;
	if (root == box && viewer == NULL && !divides) {
		linear = box_linear_part(box, box->style, &matrix);
		if (!linear)
			return 0;
		out->a = matrix.a;
		out->b = matrix.b;
		out->c = matrix.c;
		out->d = matrix.d;
		out->e = 0.0f;
		out->f = 0.0f;
		out->g = 0.0f;
		out->h = 0.0f;
	}

	/* The origin of the box's own transform, in the document. */
	box_transform_origin(box, &out->origin_x, &out->origin_y);
	if (linear)
		return 1;

	/* Succeeded: whether the map in depth, about that origin, is one. */
	return box_depth_map(box, root, viewer, out);
}

/* The point of the document a box's transform turns about: transform-origin in its reference box. */
static void
box_transform_origin(
	const struct layout_box *box,
	layout_unit *x,
	layout_unit *y)
{
	const struct css_length *origin;
	layout_unit offset_x;
	layout_unit offset_y;
	layout_unit width;
	layout_unit height;

	/* The origin, from the reference box's top left. */
	box_transform_reference(box, &offset_x, &offset_y, &width, &height);
	origin = box->style->transform_origin;
	*x = 0;
	*y = 0;
	if (origin[0].unit == CSS_UNIT_PX)
		*x = layout_from_px(origin[0].value);
	else if (css_length_relative(&origin[0]))
		*x = layout_length_percent(width, &origin[0]);
	if (origin[1].unit == CSS_UNIT_PX)
		*y = layout_from_px(origin[1].value);
	else if (css_length_relative(&origin[1]))
		*y = layout_length_percent(height, &origin[1]);
	*x += box->x + offset_x;
	*y += box->y + offset_y;
}

/*
 * Puts a point (layout units) where a map puts it.  Reports 0 when it is
 * behind the viewer, its place then being that of the nearest depth drawn.
 */
int
layout_map_point(
	const struct layout_paint_map *map,
	float x,
	float y,
	float *out_x,
	float *out_y)
{
	float dx;
	float dy;
	float w;
	int seen;

	dx = x - (float)map->origin_x;
	dy = y - (float)map->origin_y;

	/* A map without a division. */
	if (map->g == 0.0f && map->h == 0.0f) {
		*out_x = (float)map->origin_x + map->a * dx + map->c * dy + map->e;
		*out_y = (float)map->origin_y + map->b * dx + map->d * dy + map->f;
		return 1;
	}

	/* The point's distance from the viewer, held at the nearest depth drawn. */
	w = 1.0f + map->g * dx + map->h * dy;
	seen = 1;
	if (w < LAYOUT_MAP_NEAR) {
		w = LAYOUT_MAP_NEAR;
		seen = 0;
	}
	*out_x = (float)map->origin_x + (map->a * dx + map->c * dy + map->e) / w;
	*out_y = (float)map->origin_y + (map->b * dx + map->d * dy + map->f) / w;

	/* Succeeded: whether the point is before the viewer. */
	return seen;
}

/*
 * Finds the point a map puts at a place (both in layout units).  Reports 0
 * when there is none: the map flattens the plane, or the place is where only
 * a point behind the viewer would go.
 */
int
layout_map_back(
	const struct layout_paint_map *map,
	float x,
	float y,
	float *out_x,
	float *out_y)
{
	double inverse[9];
	double determinant;
	double u;
	double v;
	double q;
	double at_x;
	double at_y;
	float back_x;
	float back_y;
	float seen_x;
	float seen_y;
	int seen;

	/* The determinant of the map of the homogeneous plane, [a c e; b d f; g h 1]. */
	determinant = (double)map->a * ((double)map->d - (double)map->f * (double)map->h) -
	    (double)map->c * ((double)map->b - (double)map->f * (double)map->g) +
	    (double)map->e * ((double)map->b * (double)map->h - (double)map->d * (double)map->g);
	if (fabs(determinant) < 1e-6)
		return 0;

	/* Its cofactors, transposed: the inverse times the determinant. */
	inverse[0] = (double)map->d - (double)map->f * (double)map->h;
	inverse[1] = (double)map->e * (double)map->h - (double)map->c;
	inverse[2] = (double)map->c * (double)map->f - (double)map->e * (double)map->d;
	inverse[3] = (double)map->f * (double)map->g - (double)map->b;
	inverse[4] = (double)map->a - (double)map->e * (double)map->g;
	inverse[5] = (double)map->e * (double)map->b - (double)map->a * (double)map->f;
	inverse[6] = (double)map->b * (double)map->h - (double)map->d * (double)map->g;
	inverse[7] = (double)map->c * (double)map->g - (double)map->a * (double)map->h;
	inverse[8] = (double)map->a * (double)map->d - (double)map->c * (double)map->b;

	/* The place in the homogeneous plane of the box; the sign of q over the determinant is that of the point's w. */
	at_x = (double)x - (double)map->origin_x;
	at_y = (double)y - (double)map->origin_y;
	u = inverse[0] * at_x + inverse[1] * at_y + inverse[2];
	v = inverse[3] * at_x + inverse[4] * at_y + inverse[5];
	q = inverse[6] * at_x + inverse[7] * at_y + inverse[8];
	if (!(q / determinant > 0.0))
		return 0;

	/* The point, which must be before the viewer where the map puts it. */
	back_x = (float)((double)map->origin_x + u / q);
	back_y = (float)((double)map->origin_y + v / q);
	seen = layout_map_point(map, back_x, back_y, &seen_x, &seen_y);
	if (!seen)
		return 0;
	*out_x = back_x;
	*out_y = back_y;

	/* Succeeded: the point is found. */
	return 1;
}

/*
 * Tells whether a box's map is painted by scaling its items one by one: it
 * scales along the axes, by factors that are not negative.  The glyphs of a
 * text have one size for both axes, so a box with something inside takes that
 * way only with about the same factor on both; the others are painted as a
 * turned box is, as a picture that is mapped.
 */
int
layout_paint_map_plain(
	const struct layout_box *box,
	const struct layout_paint_map *map)
{
	const struct layout_box *child;
	float larger;
	int blank;

	/* A perspective, or a move about the eye that the painting of items one by one does not make. */
	if (map->e != 0.0f || map->f != 0.0f || map->g != 0.0f || map->h != 0.0f)
		return 0;

	/* A turn, a skew or a mirror. */
	if (fabsf(map->b) >= 1e-5f || fabsf(map->c) >= 1e-5f)
		return 0;
	if (map->a < 0.0f || map->d < 0.0f)
		return 0;

	/* About the same factor on both axes. */
	larger = fmaxf(map->a, map->d);
	if (fabsf(map->a - map->d) <= 0.01f * larger)
		return 1;

	/* Two factors, over something that may be text (the spaces between a box's tags paint nothing). */
	for (child = box->first_child; child != NULL; child = child->next) {
		blank = box_is_whitespace(child);
		if (!blank)
			return 0;
	}

	/* Succeeded: a plain scale. */
	return 1;
}

/*
 * Reports the scale the painting applies to what is painted for a box and
 * inside it, and its transform-origin in the document, when the map of the
 * box is a plain scale; 0 when it is not (or the painting maps nothing).
 */
int
layout_paint_scale(
	const struct layout_box *box,
	float *scale_x,
	float *scale_y,
	layout_unit *origin_x,
	layout_unit *origin_y)
{
	struct layout_paint_map map;

	if (!layout_paint_map(box, &map) || !layout_paint_map_plain(box, &map))
		return 0;
	*scale_x = map.a;
	*scale_y = map.d;
	*origin_x = map.origin_x;
	*origin_y = map.origin_y;
	return 1;
}

/*
 * Tells whether a box applies an effect to what is painted for it and its
 * content (and not to the layers inside it, which are painted in their own
 * turns): a transform that scales, turns or skews, or that a perspective maps,
 * a filter, a clip-path inset() or a clip: rect().
 */
static int
layout_paints_effect(
	const struct layout_box *box)
{
	struct css_matrix matrix;
	struct layout_paint_map map;
	int masked;
	int mapped;

	/* A transform with a linear part. */
	if (box_linear_part(box, box->style, &matrix))
		return 1;

	/* One that only moves in depth, seen through a perspective. */
	mapped = layout_paint_map(box, &map);
	if (mapped)
		return 1;

	/* A filter (the root's is not applied), a clip-path, a clip: rect() of a positioned box. */
	if (box->style->filter_count != 0 && box->parent != NULL)
		return 1;
	masked = css_style_masked(box->style);
	if (box->style->clip_url != NULL || box->style->clip_shape != NULL || masked)
		return 1;
	return box->style->clip_rect && (box->style->position == CSS_POSITION_ABSOLUTE || box->style->position == CSS_POSITION_FIXED);
}

/*
 * Tells whether a block makes a stacking context without an integer
 * z-index: an opacity under one, a filter or a backdrop filter, a
 * clip-path, a transform, isolation, a blend mode, a will-change that names
 * a property that makes one, layout or paint containment (which
 * content-visibility brings), or a fixed or sticky position.  An inline box
 * (a part of one cut around its blocks that stands in lines) makes one of
 * those that apply to it: not of containment, nor of a transform unless it
 * is positioned.
 * https://drafts.csswg.org/css-color-3/#transparency
 * https://drafts.fxtf.org/filter-effects-2/#BackdropFilterProperty
 * https://drafts.fxtf.org/css-masking-1/#the-clip-path
 * https://drafts.csswg.org/css-transforms-1/#transform-rendering
 * https://drafts.fxtf.org/compositing-1/#isolation
 * https://drafts.csswg.org/css-will-change-1/#will-change
 * https://drafts.csswg.org/css-contain-2/#containment-paint
 * https://drafts.csswg.org/css-position-3/#fixed-pos
 */
int
layout_makes_context(
	const struct layout_box *box)
{
	return box_makes_context(box, box->style);
}

/*
 * Tells whether a box would make a stacking context without an integer
 * z-index with a style of its element in place of its own
 * (layout_makes_context); what of the box decides which values apply (its
 * kind, display and position) is read from the box.
 */
static int
box_makes_context(
	const struct layout_box *box,
	const struct css_style *style)
{
	int masked;

	/* An inline box: what applies to it (containment does not, nor a transform unless it is positioned); a part of it between its blocks is inside the cut box. */
	if (box->kind == LAYOUT_INLINE) {
		if (box->split_part == 3)
			return 0;
		if (box_positioned_inline(box) && (style->transform_set || style->transform_own != 0 ||
		    style->offset_path != NULL))
			return 1;
		masked = css_style_masked(style);
		return style->opacity < 1.0f || style->filter_count != 0 || style->backdrop_filter_count != 0 || style->clip_url != NULL ||
		    style->clip_shape != NULL || style->isolation != 0 || style->mix_blend_mode != 0 || (style->will_change_contains & CSS_WILL_CHANGE_INLINE) != 0 ||
		    style->position == CSS_POSITION_STICKY || masked;
	}

	/* What its style makes (the style tells which values do, for the style engine to tell a change of them apart), containment only where it applies. */
	return css_style_makes_context(style, box_containment_applies(box));
}

/*
 * Tells whether a box is painted in its own turn of its stacking context:
 * a positioned box (an inline replaced box and a relatively or stickily
 * positioned inline box too), a flex or grid item with a z-index (which
 * stacks as a positioned box does without being positioned), or a block,
 * an inline replaced box or an inline box that makes a stacking context
 * (layout_makes_context; stacked as a positioned box with z-index 0, an
 * inline box with what its lines hold) unless a box around it, up to the
 * nearest layer (that one included), applies an effect (a scale, a filter,
 * a clip-path, a clip rect) that would not reach it painted in its own
 * turn: that box stays in the flow.
 * https://drafts.csswg.org/css2/#elaborate-stacking-contexts
 * https://drafts.csswg.org/css-flexbox-1/#painting
 * https://drafts.csswg.org/css-grid-2/#z-order
 */
int
layout_is_layered(
	const struct layout_box *box)
{
	const struct layout_box *up;
	int preserves;
	int in_3d;

	/*
	 * Positioned boxes (an inline replaced box and a relatively or stickily positioned inline box too), and flex and grid
	 * items with a z-index.
	 */
	if (layout_is_positioned(box) || box_positioned_inline(box) || layout_z_index_applies(box))
		return 1;

	/* An element that keeps the depth of its children, and the planes of the 3D rendering context it makes. */
	if ((box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_REPLACED) && box->parent != NULL && box->node_element) {
		preserves = css_style_preserves_3d(box->style);
		if (preserves)
			return 1;
	}
	in_3d = layout_box_in_3d(box);
	if (in_3d)
		return 1;

	/* Only a block, an inline replaced box or an inline box under the root that makes a stacking context is layered otherwise. */
	if ((box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_REPLACED && box->kind != LAYOUT_INLINE) || box->parent == NULL || !layout_makes_context(box))
		return 0;

	/* Not inside an effect, up to the nearest layer (which paints its effect on its own content only). */
	for (up = box->parent; up != NULL; up = up->parent) {
		if (layout_paints_effect(up))
			return 0;
		if (layout_is_positioned(up) || layout_z_index_applies(up))
			break;
	}

	/* A layer of its own. */
	return 1;
}

/*
 * Tells whether a box is an inline replaced box (an image, a frame or a
 * control in its line) or an inline box that is relatively or stickily
 * positioned: it is painted in its own turn as a positioned box is, where its
 * lines put it.  A part of an inline box cut around its blocks that stands
 * between them is painted with the cut box (a block of its own) instead.
 * https://drafts.csswg.org/css2/#elaborate-stacking-contexts
 */
static int
box_positioned_inline(
	const struct layout_box *box)
{
	if (box->kind != LAYOUT_REPLACED && (box->kind != LAYOUT_INLINE || box->split_part == 3))
		return 0;
	return box->style->position == CSS_POSITION_RELATIVE || box->style->position == CSS_POSITION_STICKY;
}

/* Tells whether a line holds a piece of an inline box of its block (the box's own, or one of a box inside it). */
int
layout_line_has(
	const struct layout_line *line,
	const struct layout_box *block,
	const struct layout_box *box)
{
	const struct layout_box *node;
	size_t item;

	for (item = 0; item < line->fragment_count; item++) {
		for (node = line->fragments[item].box; node != NULL && node != block; node = node->parent) {
			if (node == box)
				return 1;
		}
	}
	for (item = 0; item < line->decoration_count; item++) {
		if (line->decorations[item].box == box)
			return 1;
	}
	return 0;
}

/* Finds the run of a block's lines that hold pieces of an inline box, searching outwards from the hint. */
int
layout_inline_line_run(
	const struct layout_box *block,
	const struct layout_box *box,
	struct layout_run_hint *hint,
	size_t *from,
	size_t *to)
{
	size_t start;
	size_t index;
	size_t distance;
	size_t next;
	int found;

	/* A line of the run: the hint's, then the lines either side of it, one further out each time. */
	start = hint->block == block && hint->line < block->line_count ? hint->line : 0;
	found = 0;
	index = start;
	for (distance = 0; !found && (start + distance < block->line_count || distance <= start); distance++) {
		if (start + distance < block->line_count && layout_line_has(&block->lines[start + distance], block, box)) {
			index = start + distance;
			found = 1;
		} else if (distance > 0 && distance <= start && layout_line_has(&block->lines[start - distance], block, box)) {
			index = start - distance;
			found = 1;
		}
	}
	if (!found)
		return 0;

	/*
	 * The whole run around it, over the empty lines (a break's, which hold no piece) between its lines: an empty line
	 * joins the run only when a line beyond it holds a piece too.
	 */
	*from = index;
	for (next = index; next > 0; next--) {
		if (layout_line_has(&block->lines[next - 1U], block, box))
			*from = next - 1U;
		else if (block->lines[next - 1U].fragment_count != 0)
			break;
	}
	*to = index + 1U;
	for (next = index + 1U; next < block->line_count; next++) {
		if (layout_line_has(&block->lines[next], block, box))
			*to = next + 1U;
		else if (block->lines[next].fragment_count != 0)
			break;
	}
	hint->block = block;
	hint->line = *from;
	return 1;
}

/*
 * Finds the innermost positioned inline box around a piece of a block's lines
 * (the piece itself when it is one), up to the block: the layer whose turn
 * paints the piece, or NULL when the block's own painting does.
 */
const struct layout_box *
layout_line_layer(
	const struct layout_box *piece,
	const struct layout_box *block)
{
	const struct layout_box *node;

	for (node = piece->kind == LAYOUT_INLINE ? piece : piece->parent; node != NULL && node != block && node->kind == LAYOUT_INLINE; node = node->parent) {
		if (layout_is_layered(node))
			return node;
	}
	return NULL;
}

/* The position of a box out of the flow (what it escapes up to its containing block), else 0. */
static int
box_escape(
	const struct layout_box *box)
{
	if (!box->out_of_flow)
		return 0;
	if (box->style->position == CSS_POSITION_ABSOLUTE || box->style->position == CSS_POSITION_FIXED)
		return box->style->position;
	return 0;
}

/*
 * Lists the boxes that clip a layer's painting to their padding boxes: its
 * ancestors that clip their overflow and that it does not escape, the
 * nearest first, at most max of them (the outermost ones when there are more,
 * as the renderers keep the outermost clips); reports how many.  An absolute box
 * escapes the ancestors up to its containing block, a fixed one in a box that
 * contains it the same, and a fixed one in the viewport all of them; a box
 * inside one escapes what that one escapes.
 */
int
layout_layer_clips(
	const struct layout_box *layer,
	const struct layout_box **around,
	int max)
{
	const struct layout_box *up;
	int count;
	int escape;

	/* What the layer itself escapes: a fixed one in the viewport all, one out of the flow the boxes below its containing block. */
	count = 0;
	if (max <= 0)
		return 0;
	if (layer->kind == LAYOUT_BLOCK && layout_fixed_to_viewport(layer))
		return 0;
	escape = layer->kind == LAYOUT_BLOCK ? box_escape(layer) : 0;

	/* Each ancestor: a clipping one counts once the containing block is reached; past max, the nearest are dropped. */
	for (up = layout_above(layer); up != NULL; up = layout_above(up)) {
		if ((escape == CSS_POSITION_ABSOLUTE && layout_contains_absolute(up)) ||
		    (escape == CSS_POSITION_FIXED && layout_contains_fixed(up)))
			escape = 0;
		if (escape == 0 && layout_clip_axes(up) != 0U) {
			if (count == max) {
				memmove(around, around + 1, (size_t)(max - 1) * sizeof(*around));
				count--;
			}
			around[count++] = up;
		}

		/* What an ancestor out of the flow escapes, the layer escapes too. */
		if (up->kind != LAYOUT_BLOCK)
			continue;
		if (layout_fixed_to_viewport(up))
			break;
		if (escape == 0)
			escape = box_escape(up);
	}

	/* The count. */
	return count;
}

/*
 * Tells whether a box clips its content to its padding box: its overflow
 * is not visible, and is not the viewport's (the root's overflow, or the
 * body's when the root's is visible, goes to the viewport).
 */
int
layout_clips(
	const struct layout_box *box)
{
	const struct dom_element *element;
	int is_body;

	/* Visible on both axes clips nothing. */
	if (box->style->overflow_x == CSS_OVERFLOW_VISIBLE && box->style->overflow_y == CSS_OVERFLOW_VISIBLE)
		return 0;

	/* A table does not scroll: of the values only hidden and clip cut it. */
	if ((box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE) &&
	    box->style->overflow_x != CSS_OVERFLOW_HIDDEN && box->style->overflow_x != CSS_OVERFLOW_CLIP &&
	    box->style->overflow_y != CSS_OVERFLOW_HIDDEN && box->style->overflow_y != CSS_OVERFLOW_CLIP)
		return 0;

	/* The root's overflow is the viewport's. */
	if (box->parent == NULL)
		return 0;

	/* So is the body's, when the root leaves its own visible. */
	is_body = 0;
	if (box->node != NULL && box->node->type == DOM_ELEMENT && box->parent->parent == NULL) {
		element = (const struct dom_element *)box->node;
		is_body = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BODY);
	}

	/* The body gives its overflow to the viewport when the root keeps visible and propagation is not stopped. */
	if (is_body &&
	    !layout_propagation_stopped(box->parent) &&
	    box->parent->style->overflow_x == CSS_OVERFLOW_VISIBLE &&
	    box->parent->style->overflow_y == CSS_OVERFLOW_VISIBLE)
		return 0;

	/* Any other box clips. */
	return 1;
}

/* Tells whether a box clips its content by paint containment, whatever its overflow (css-contain-2 section 3.3); the root's content is the page's. */
static int
box_clips_contained(
	const struct layout_box *box)
{
	if (box->parent == NULL || ((box->style->contain & 4U) == 0 && box->style->content_visibility == 0))
		return 0;

	/* Where paint containment applies to the box. */
	return (layout_containment(box) & 4U) != 0;
}

/*
 * Tells on which axes a box clips the painting of its content to its padding
 * box (LAYOUT_CLIP_X, LAYOUT_CLIP_Y; 0 when it does not clip): an axis left
 * visible beside clip on the other axis is not clipped, and paint containment
 * clips both.
 */
unsigned
layout_clip_axes(
	const struct layout_box *box)
{
	unsigned axes;

	/* Paint containment clips both axes. */
	if (box_clips_contained(box))
		return LAYOUT_CLIP_X | LAYOUT_CLIP_Y;

	/* A box that does not clip clips no axis. */
	if (!layout_clips(box))
		return 0U;

	/* Both axes, less one left visible beside clip. */
	axes = LAYOUT_CLIP_X | LAYOUT_CLIP_Y;
	if (box->style->overflow_x == CSS_OVERFLOW_VISIBLE && box->style->overflow_y == CSS_OVERFLOW_CLIP)
		axes &= ~LAYOUT_CLIP_X;
	if (box->style->overflow_y == CSS_OVERFLOW_VISIBLE && box->style->overflow_x == CSS_OVERFLOW_CLIP)
		axes &= ~LAYOUT_CLIP_Y;
	return axes;
}

/*
 * Finds the radii of a box's border box corners in layout units (CSS_TOP_LEFT
 * and on, horizontal then vertical; a percentage is of the border box's width
 * or height), shrunk together when two on a side would overlap.  A corner is
 * round only when both of its radii are.  Reports whether any corner is round.
 */
int
layout_border_radii(
	const struct layout_box *box,
	layout_unit radius[4][2])
{
	const struct css_length *length;
	layout_unit whole[2];
	float factor;
	float room;
	int corner;
	int axis;
	int round;

	/* The border box's width and height. */
	whole[0] = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	whole[1] = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* Each radius: pixels, or a percentage of the width (horizontal) or the height (vertical). */
	round = 0;
	for (corner = 0; corner < 4; corner++) {
		for (axis = 0; axis < 2; axis++) {
			length = &box->style->radius[corner][axis];
			radius[corner][axis] = 0;
			if (length->unit == CSS_UNIT_PX)
				radius[corner][axis] = layout_from_px(length->value);
			if (css_length_relative(length))
				radius[corner][axis] = layout_length_percent(whole[axis], length);
			if (radius[corner][axis] < 0)
				radius[corner][axis] = 0;
		}
		if (radius[corner][0] == 0 || radius[corner][1] == 0) {
			radius[corner][0] = 0;
			radius[corner][1] = 0;
		} else {
			round = 1;
		}
	}

	/* A square box needs no shape. */
	if (!round)
		return 0;

	/* The radii shrink by the same factor until no two on a side overlap (the sum of two very long ones is only had as a float). */
	factor = 1.0f;
	room = (float)whole[0] / ((float)radius[CSS_TOP_LEFT][0] + (float)radius[CSS_TOP_RIGHT][0] + 1.0f);
	if (room < factor)
		factor = room;
	room = (float)whole[0] / ((float)radius[CSS_BOTTOM_LEFT][0] + (float)radius[CSS_BOTTOM_RIGHT][0] + 1.0f);
	if (room < factor)
		factor = room;
	room = (float)whole[1] / ((float)radius[CSS_TOP_LEFT][1] + (float)radius[CSS_BOTTOM_LEFT][1] + 1.0f);
	if (room < factor)
		factor = room;
	room = (float)whole[1] / ((float)radius[CSS_TOP_RIGHT][1] + (float)radius[CSS_BOTTOM_RIGHT][1] + 1.0f);
	if (room < factor)
		factor = room;
	if (factor < 1.0f) {
		for (corner = 0; corner < 4; corner++) {
			radius[corner][0] = (layout_unit)((float)radius[corner][0] * factor);
			radius[corner][1] = (layout_unit)((float)radius[corner][1] * factor);
		}
	}

	/* The box has round corners. */
	return 1;
}

/*
 * Finds the radii of a box's padding box corners: the border box's less the
 * borders beside them (none below 0).  Reports whether any corner is round.
 */
int
layout_padding_radii(
	const struct layout_box *box,
	layout_unit radius[4][2])
{
	int corner;
	int round;

	/* A square border box has a square padding box. */
	if (!layout_border_radii(box, radius))
		return 0;

	/* Each radius less the border on its side; a corner with a radius of 0 is square. */
	round = 0;
	for (corner = 0; corner < 4; corner++) {
		radius[corner][0] -= corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? box->border[CSS_LEFT] : box->border[CSS_RIGHT];
		radius[corner][1] -= corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? box->border[CSS_TOP] : box->border[CSS_BOTTOM];
		if (radius[corner][0] <= 0 || radius[corner][1] <= 0) {
			radius[corner][0] = 0;
			radius[corner][1] = 0;
		} else {
			round = 1;
		}
	}
	return round;
}

/*
 * Tells whether a box is a table that has captions, which stand outside its borders, or whose borders are collapsed into
 * its cells' ones: neither has a padding box to clip to, and other browsers clip both to the border box of the whole.
 */
static int
box_clips_table_whole(
	const struct layout_box *box)
{
	/* Only a table. */
	if (box->style->display != CSS_DISPLAY_TABLE && box->style->display != CSS_DISPLAY_INLINE_TABLE)
		return 0;

	/* Collapsed borders, or captions. */
	return box->style->border_collapse || box->table_caption_top != 0 || box->table_caption_bottom != 0;
}

/*
 * Finds what a box that clips its overflow leaves of its content: its padding box, or the box overflow-clip-margin says
 * grown by its length when overflow is clip on both axes, or no axis scrolls under paint containment (a box that scrolls
 * clips to its padding box, and one that clips one axis alone does, as in other browsers).  The corners are round only
 * when both axes are clipped.
 * https://drafts.csswg.org/css-overflow-4/#overflow-clip-margin
 * Returns the axes clipped (layout_clip_axes): 0 leaves *area alone.
 */
unsigned
layout_clip_area(
	const struct layout_box *box,
	struct layout_clip_area *area)
{
	const struct css_style *style;
	layout_unit out[4];
	layout_unit grown;
	layout_unit *radius;
	float ratio;
	unsigned axes;
	int contained;
	int margin;
	int corner;
	int axis;
	int side;

	/* A box that does not clip leaves everything. */
	axes = layout_clip_axes(box);
	if (axes == 0U)
		return 0U;

	/* The padding box, and its corners. */
	memset(area, 0, sizeof(*area));
	area->axes = axes;
	area->x = box->x + box->border[CSS_LEFT];
	area->y = box->y + box->border[CSS_TOP];
	area->width = box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT];
	area->height = box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];
	if (axes == (LAYOUT_CLIP_X | LAYOUT_CLIP_Y))
		area->rounded = layout_padding_radii(box, area->radius);

	/* A table whose borders are not around all it holds keeps the whole of its box, captions and collapsed borders too. */
	if (!area->rounded && box_clips_table_whole(box)) {
		area->x = box->x;
		area->y = box->y;
		area->width += box->border[CSS_LEFT] + box->border[CSS_RIGHT];
		area->height += box->border[CSS_TOP] + box->border[CSS_BOTTOM];
		return axes;
	}

	/* Most boxes have no margin to their clip. */
	style = box->style;
	margin = style->clip_margin != 0.0f || style->clip_margin_box != CSS_CLIP_PADDING_BOX;
	if (!margin)
		return axes;

	/* It applies when both axes are clip; under paint containment a visible one is clipped too. */
	contained = box_clips_contained(box);
	if (style->overflow_x != CSS_OVERFLOW_CLIP && (!contained || style->overflow_x != CSS_OVERFLOW_VISIBLE))
		return axes;
	if (style->overflow_y != CSS_OVERFLOW_CLIP && (!contained || style->overflow_y != CSS_OVERFLOW_VISIBLE))
		return axes;

	/* How far the clip is outside the padding box on each side (inside it below 0); a margin past any screen is held, so that the sums stay within a layout unit. */
	if (style->clip_margin < BOX_CLIP_MARGIN_MAX)
		grown = layout_from_px(style->clip_margin);
	else
		grown = layout_from_px(BOX_CLIP_MARGIN_MAX);
	for (side = 0; side < 4; side++) {
		out[side] = grown;
		if (style->clip_margin_box == CSS_CLIP_BORDER_BOX)
			out[side] += box->border[side];
		else if (style->clip_margin_box == CSS_CLIP_CONTENT_BOX)
			out[side] -= box->padding[side];
	}
	area->x -= out[CSS_LEFT];
	area->y -= out[CSS_TOP];
	area->width += out[CSS_LEFT] + out[CSS_RIGHT];
	area->height += out[CSS_TOP] + out[CSS_BOTTOM];

	/*
	 * Each round corner grows with it, one smaller than what it grows by by less, so that a small curve stays one
	 * (css-backgrounds section 6.1.1); a square one stays square.
	 */
	area->rounded = 0;
	for (corner = 0; corner < 4; corner++) {
		radius = area->radius[corner];
		for (axis = 0; axis < 2 && radius[axis] > 0; axis++) {
			if (axis == 0)
				side = corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? CSS_LEFT : CSS_RIGHT;
			else
				side = corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? CSS_TOP : CSS_BOTTOM;
			ratio = 0.0f;
			if (radius[axis] < out[side])
				ratio = (float)radius[axis] / (float)out[side] - 1.0f;
			radius[axis] += (layout_unit)((float)out[side] * (1.0f + ratio * ratio * ratio));
		}
		if (radius[0] <= 0 || radius[1] <= 0) {
			radius[0] = 0;
			radius[1] = 0;
		} else {
			area->rounded = 1;
		}
	}
	return axes;
}

/*
 * Tells whether a rectangle with rounded corners (radii as layout_border_radii
 * gives them) holds a point: inside the rectangle, and, in a corner's square,
 * the pixel at the point (the point and a pixel right and down) reaching
 * inside the corner's ellipse, as a pointer's pixel is tested against a curve.
 */
int
layout_round_holds(
	layout_unit left,
	layout_unit top,
	layout_unit width,
	layout_unit height,
	const layout_unit radius[4][2],
	layout_unit x,
	layout_unit y)
{
	float across;
	float down;
	layout_unit centre_x;
	layout_unit centre_y;
	layout_unit near_x;
	layout_unit near_y;
	int corner;
	int right;
	int bottom;

	/* Outside the rectangle. */
	if (x < left || x >= left + width || y < top || y >= top + height)
		return 0;

	/* Each round corner: a point in its square must be inside its ellipse. */
	for (corner = 0; corner < 4; corner++) {
		if (radius[corner][0] <= 0 || radius[corner][1] <= 0)
			continue;
		right = corner == CSS_TOP_RIGHT || corner == CSS_BOTTOM_RIGHT;
		bottom = corner == CSS_BOTTOM_RIGHT || corner == CSS_BOTTOM_LEFT;
		centre_x = right ? left + width - radius[corner][0] : left + radius[corner][0];
		centre_y = bottom ? top + height - radius[corner][1] : top + radius[corner][1];
		if (right ? x < centre_x : x >= centre_x)
			continue;
		if (bottom ? y < centre_y : y >= centre_y)
			continue;
		near_x = x;
		if (!right)
			near_x = x + LAYOUT_UNIT < centre_x ? x + LAYOUT_UNIT : centre_x;
		near_y = y;
		if (!bottom)
			near_y = y + LAYOUT_UNIT < centre_y ? y + LAYOUT_UNIT : centre_y;
		across = (float)(near_x - centre_x) / (float)radius[corner][0];
		down = (float)(near_y - centre_y) / (float)radius[corner][1];
		if (across * across + down * down > 1.0f)
			return 0;
	}

	/* Inside every corner. */
	return 1;
}

/*
 * Picks the font a key of the ch, ex, cap and ic units names, as
 * layout_font_of picks the font text is drawn with (the first family's face,
 * the faces it falls back on, and the face a character is found in).
 */
static void
layout_measure_font(
	struct text_system *text,
	uint32_t scope,
	const struct css_zero_font *font,
	struct text_font *picked)
{
	const void *families[CSS_FAMILIES_MAX];
	struct text_variation variation;
	float optical;
	int monospace;
	int index;

	/* The monospace family uses the monospace face. */
	monospace = 0;
	if (font->generic_family == CSS_FAMILY_MONOSPACE)
		monospace = 1;
	text_select_font(text, monospace, font->size, font->weight, picked);
	if (font->generic_family == CSS_FAMILY_MATH)
		text_select_math(text, picked);

	/* A language that chooses the forms of the kanji chooses them here too. */
	if (font->language != CSS_LANGUAGE_DEFAULT)
		picked->japanese = font->language == CSS_LANGUAGE_JAPANESE;

	/* The units are of the adjusted size; the ratio of a face is asked of it with none. */
	if (font->measure != CSS_FONT_MEASURE_ASPECT) {
		picked->font_adjust_metric = font->font_adjust_metric;
		picked->font_adjust = font->font_adjust;
	}

	/* The families of the list the page's web fonts have draw before the default face, a generic family (NULL) being it. */
	if (text_family_count(text) != 0) {
		for (index = 0; index < font->family_count; index++) {
			families[index] = font->families[index];
			if (((font->family_generics >> index) & 1U) != 0)
				families[index] = NULL;
		}
		optical = 0.0f;
		if (font->optical != 0)
			optical = layout_optical_size(font->size);
		layout_font_variation(font->stretch, optical, font->variation_settings, &variation);
		(void)text_select_families(text, scope, families, (size_t)font->family_count, NULL, font->weight, font->italic, &variation, picked, NULL);
	}
}

/*
 * Measures the width in pixels of the digit 0 of the font a ch is measured
 * with.  Negative when the text cannot tell.
 */
float
layout_zero_width(
	struct text_system *text,
	uint32_t scope,
	const struct css_zero_font *font)
{
	struct text_font picked;
	struct text_glyph glyph;
	int error;

	/* The font text of the key would be drawn with. */
	layout_measure_font(text, scope, font, &picked);

	/* The advance of the 0, in the units layout places it with. */
	error = text_glyph(text, &picked, 0x30U, 0, &glyph);
	if (error != 0)
		return -1.0f;

	/* Succeeded: the width in pixels. */
	return (float)glyph.advance_units / 64.0f;
}

/*
 * Measures what a font-relative length is measured by besides ch (font's
 * measure): the height of the letter x, the height of the capitals or the
 * advance of an ideograph (U+6C34), in pixels.  Negative when the font does
 * not tell it.
 */
float
layout_font_measure(
	struct text_system *text,
	uint32_t scope,
	const struct css_zero_font *font)
{
	struct text_font picked;
	struct text_metrics metrics;
	struct text_glyph glyph;
	struct text_math math;
	float height;
	int error;

	/* The font text of the key would be drawn with. */
	layout_measure_font(text, scope, font, &picked);

	/* Each measure is taken as CSS Values 4 gives it. */
	switch (font->measure) {
	case CSS_FONT_MEASURE_X:
		/* The face's x-height, else the height of its letter x. */
		error = text_font_x_height(text, &picked, &height);
		if (error == 0)
			return height;
		error = text_letter_height(text, &picked, 0x78U, &height);
		if (error == 0)
			return height;
		break;
	case CSS_FONT_MEASURE_CAP:
		/* The face's cap height, else the height of its letter H, else its ascent. */
		error = text_font_cap_height(text, &picked, &height);
		if (error == 0)
			return height;
		error = text_letter_height(text, &picked, 0x48U, &height);
		if (error == 0)
			return height;
		error = text_font_metrics(text, &picked, &metrics);
		if (error == 0)
			return (float)metrics.ascent;
		break;
	case CSS_FONT_MEASURE_ASPECT:
		/* The ratio of the face that gives the font's measures. */
		return text_face_aspect(text, picked.face, font->font_adjust_metric);
	case CSS_FONT_MEASURE_SCRIPT:
		/* The face's MATH table's share for scripts. */
		error = text_font_math(text, &picked, &math);
		if (error == 0)
			return math.script;
		break;
	case CSS_FONT_MEASURE_SCRIPT_SCRIPT:
		/* And the one for scripts of scripts. */
		error = text_font_math(text, &picked, &math);
		if (error == 0)
			return math.script_script;
		break;
	case CSS_FONT_MEASURE_IDEOGRAPH:
		/* The advance of the ideograph, from the face that has it. */
		error = text_glyph(text, &picked, 0x6c34U, 0, &glyph);
		if (error == 0 && glyph.index != 0U)
			return (float)glyph.advance_units / 64.0f;
		break;
	default:
		break;
	}

	/* The font does not tell it. */
	return -1.0f;
}

/*
 * Sets whether a font selected for a style takes the Japanese forms of the
 * kanji: by the language the style declares, else as the text system chose.
 */
void
layout_font_language(
	const struct css_style *style,
	struct text_font *font)
{
	/* A language that does not choose the forms leaves the text system's choice. */
	if (style->language == CSS_LANGUAGE_DEFAULT)
		return;
	font->japanese = style->language == CSS_LANGUAGE_JAPANESE;
}

/* Tells whether a remembered font is the one a style's families pick from a default face under the text system's faces of a serial. */
static int
box_font_memo_holds(
	const struct layout_font_memo *memo,
	uint64_t serial,
	const struct css_style *style,
	float optical,
	int default_face)
{
	int index;

	if (memo->serial != serial || memo->family_count != style->family_count || memo->family_generics != style->family_generics || memo->weight != (int)style->font_weight ||
	    memo->italic != style->font_italic || memo->default_face != default_face)
		return 0;
	if (memo->stretch != style->font_stretch || memo->optical != optical || memo->variation_settings != style->font_variation_settings)
		return 0;
	for (index = 0; index < style->family_count; index++) {
		if (memo->families[index] != style->families[index] || memo->palettes[index] != style->font_palettes[index])
			return 0;
	}
	return 1;
}

/* The optical size a font size asks for under font-optical-sizing: auto: the size in whole pixels, so that close sizes share a face. */
float
layout_optical_size(
	float size)
{
	/* The nearest whole pixel. */
	return floorf(size + 0.5f);
}

/*
 * Reads what a normalized font-variation-settings value gives each axis: the
 * atom lists each tag in quotes, a space and its number, joined by commas
 * (NULL for normal).  The latest value of a tag counts.
 */
void
layout_variation_settings(
	const struct vm_string *settings,
	struct text_axes *axes)
{
	char number[64];
	uint32_t tag;
	uint16_t unit;
	size_t at;
	size_t end;
	size_t index;
	int valid;

	/* Nothing given. */
	memset(axes, 0, sizeof(*axes));
	if (settings == NULL)
		return;

	/* Each entry: a quote, four letters, a quote, a space and the number. */
	for (at = 0; at + 7U < settings->length; at = end + 2U) {
		/* The tag, whose letters are printable ASCII. */
		tag = 0;
		valid = 1;
		for (index = 0; index < 4U; index++) {
			unit = vm_string_at(settings, at + 1U + index);
			if (unit < 0x20U || unit > 0x7eU)
				valid = 0;
			tag = (tag << 8) | (uint32_t)(unit & 0xffU);
		}

		/* The number runs to the next comma or the end. */
		for (end = at + 7U; end < settings->length; end++) {
			unit = vm_string_at(settings, end);
			if (unit == ',')
				break;
		}
		index = 0;
		while (index + 1U < sizeof(number) && at + 7U + index < end) {
			number[index] = (char)vm_string_at(settings, at + 7U + index);
			index++;
		}
		number[index] = '\0';
		if (valid)
			text_axes_put(axes, tag, (float)strtod(number, NULL));
	}
}

/* What a style asks of the axes of a variable font besides its weight. */
void
layout_font_variation(
	float stretch,
	float optical,
	const struct vm_string *settings,
	struct text_variation *variation)
{
	/* The width, the optical size and the settings. */
	variation->stretch = stretch;
	variation->optical = optical;
	layout_variation_settings(settings, &variation->settings);
}

/* Gives the characters a font-variant-caps value draws as small capitals (TEXT_CAPS_*). */
static unsigned
box_font_caps(
	int caps)
{
	/* The letters, every character, or all but the letters upper case changes; titling capitals are the face's own. */
	switch (caps) {
	case CSS_FONT_CAPS_SMALL:
	case CSS_FONT_CAPS_PETITE:
		return TEXT_CAPS_LOWER;
	case CSS_FONT_CAPS_ALL_SMALL:
	case CSS_FONT_CAPS_ALL_PETITE:
		return TEXT_CAPS_LOWER | TEXT_CAPS_OTHER;
	case CSS_FONT_CAPS_UNICASE:
		return TEXT_CAPS_OTHER;
	default:
		break;
	}

	/* Succeeded: none. */
	return 0U;
}

/*
 * Reads what font-feature-settings says of a feature, whose tag is given in
 * its quotes: the first digit of its value, 1 when it has none, and -1 when
 * the feature is not named.
 */
static int
box_font_feature(
	const struct css_style *style,
	const char *name)
{
	const struct vm_string *settings;
	size_t length;
	size_t at;
	size_t index;

	/* The last setting of the feature counts; its value is after a space (none: 1). */
	settings = style->font_feature_settings;
	if (settings == NULL)
		return -1;
	length = strlen(name);
	for (at = settings->length; at > 0; at--) {
		for (index = 0; index < length; index++) {
			if (at - 1U + index >= settings->length || vm_string_at(settings, at - 1U + index) != (uint16_t)name[index])
				break;
		}
		if (index < length)
			continue;
		index += at - 1U;
		if (index + 1U >= settings->length || vm_string_at(settings, index) != ' ')
			return 1;
		return (int)vm_string_at(settings, index + 1U) - '0';
	}

	/* The feature is not named. */
	return -1;
}

/*
 * Gives a font what its style asks of it beyond the choice of a face: whether its pairs are not kerned, whether its
 * full-width glyphs take the room of their ink, and its size adjustment.
 */
void
layout_font_features(
	const struct css_style *style,
	struct text_font *font)
{
	int kern;
	int named;

	/* font-size-adjust, whose metrics the style and the text count alike (css_font_adjust, text_font_adjust). */
	font->font_adjust_metric = style->font_adjust_metric;
	font->font_adjust = style->font_adjust;

	/* What the style names goes before font-kerning. */
	kern = box_font_feature(style, "\"kern\"");
	font->no_kern = TEXT_KERN_ALL;
	if (kern == 0)
		font->no_kern = TEXT_KERN_NONE;
	else if (kern < 0 && style->font_kerning == CSS_FONT_KERNING_NONE)
		font->no_kern = TEXT_KERN_NONE;

	/* The characters font-variant-caps draws as small capitals. */
	font->caps = box_font_caps(style->font_variant_caps);

	/* The alternates the style's features ask for. */
	font->alternates = 0U;
	font->line = TEXT_LINE_ACROSS;
	named = box_font_feature(style, "\"palt\"");
	if (named > 0)
		font->alternates |= TEXT_ALTERNATE_PALT;
	named = box_font_feature(style, "\"halt\"");
	if (named > 0)
		font->alternates |= TEXT_ALTERNATE_HALT;
	named = box_font_feature(style, "\"vpal\"");
	if (named > 0)
		font->alternates |= TEXT_ALTERNATE_VPAL;
	named = box_font_feature(style, "\"vhal\"");
	if (named > 0)
		font->alternates |= TEXT_ALTERNATE_VHAL;

	/* The proportional forms too are asked for by font-variant-east-asian, which the feature named goes before. */
	named = box_font_feature(style, "\"pwid\"");
	if (named > 0 || (named < 0 && style->font_east_asian_proportional != 0))
		font->alternates |= TEXT_ALTERNATE_PWID;

	/*
	 * A run of full-width punctuation closes up unless text-spacing-trim keeps it apart or the style names alternates
	 * of its own, for either direction of line.
	 */
	font->trims = 0;
	if (style->text_spacing_trim != CSS_TEXT_SPACING_TRIM_SPACE_ALL && font->alternates == 0U)
		font->trims = 1;

	/* A box of a vertical mode not laid out as a logical one has none of them. */
	if (style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		font->alternates = 0U;
}

/*
 * Picks the font a style draws text with.
 */
void
layout_font_of(
	const struct layout_tree *tree,
	const struct css_style *style,
	struct text_font *font)
{
	const void *families[CSS_FAMILIES_MAX];
	struct layout_font_memo *memo;
	struct text_variation variation;
	float optical;
	float keyed;
	int sized;
	uintptr_t hash;
	uint64_t serial;
	int monospace;
	int failed;
	int index;

	/* The monospace family uses the monospace face. */
	monospace = 0;
	if (style->generic_family == CSS_FAMILY_MONOSPACE)
		monospace = 1;
	text_select_font(tree->text, monospace, style->font_size, style->font_weight, font);
	if (style->generic_family == CSS_FAMILY_MATH)
		text_select_math(tree->text, font);
	layout_font_language(style, font);
	font->slant = style->font_italic;
	layout_font_features(style, font);

	/* A vertical box, laid out as a horizontal one, has no alternates across the line (the text of one sets its own). */
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB)
		font->alternates = 0U;

	/* The families of the list the page's web fonts have draw before it, in the list's order; a generic family (NULL) is the default face in its place. */
	if (text_family_count(tree->text) == 0)
		return;

	/* The optical size the style asks for; until a font takes one it is no part of what is remembered. */
	optical = 0.0f;
	if ((style->font_non_shorthand & CSS_FONT_OPTICAL_NONE) == 0)
		optical = layout_optical_size(style->font_size);
	keyed = 0.0f;
	sized = text_optical_sizes(tree->text);
	if (sized)
		keyed = optical;

	/* The same list, weight, style and default face picked under the same faces of the text system pick the same again. */
	memo = NULL;
	serial = text_select_serial(tree->text);
	if (tree->font_memo != NULL && serial != 0) {
		hash = (uintptr_t)style->family_count * 31U + (uintptr_t)style->font_weight * 7U + (uintptr_t)style->font_italic +
		    (uintptr_t)font->default_face * 3U;
		hash = hash * 31U + ((uintptr_t)style->font_variation_settings >> 4) + (uintptr_t)style->font_stretch * 3U + (uintptr_t)keyed;
		for (index = 0; index < style->family_count; index++)
			hash = hash * 31U + ((uintptr_t)style->families[index] >> 4) + (uintptr_t)style->font_palettes[index] * 5U;
		memo = &tree->font_memo[(hash ^ (hash >> 12)) & (LAYOUT_FONT_MEMO - 1)];
		if (box_font_memo_holds(memo, serial, style, keyed, font->default_face)) {
			font->face = memo->face;
			font->composite = memo->composite;
			return;
		}
	}
	for (index = 0; index < style->family_count; index++) {
		families[index] = style->families[index];
		if (((style->family_generics >> index) & 1U) != 0)
			families[index] = NULL;
	}
	layout_font_variation(style->font_stretch, optical, style->font_variation_settings, &variation);
	failed = text_select_families(tree->text, tree->font_scope, families, (size_t)style->family_count, style->font_palettes, style->font_weight, style->font_italic, &variation, font, &serial);

	/* Remembered under the faces the pick was made under (picking may have opened one; another thread may open one after); a pick that could not grow the chain is not. */
	if (memo != NULL && !(failed != 0 && font->composite == 0)) {
		memo->serial = serial;
		for (index = 0; index < style->family_count; index++) {
			memo->families[index] = style->families[index];
			memo->palettes[index] = style->font_palettes[index];
		}
		memo->family_count = style->family_count;
		memo->family_generics = style->family_generics;
		memo->weight = (int)style->font_weight;
		memo->italic = style->font_italic;
		memo->stretch = style->font_stretch;
		memo->optical = keyed;
		memo->variation_settings = style->font_variation_settings;
		memo->default_face = font->default_face;
		memo->face = font->face;
		memo->composite = font->composite;
	}
}

/*
 * Gives a box its own copies of its style's tracks.
 *
 * The layout writes the repeats and the implicit tracks it adds into the
 * box's template tracks, and the engine's shared values must not be written,
 * so the box points its style at copies in the tree's arena (which the tree
 * frees with the box).  A box that has them already is left as it is.
 */
int
layout_box_own_tracks(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct css_style *style;

	/* A box that was given its copies keeps them. */
	if (box->own_columns != NULL)
		return 0;

	/* The copies are made for the style the layout writes. */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	return box_own_rooms(tree, box, style);
}

/* Gives a box its own copies of the tracks of a style (its own copy of the box's style) and points the style at them (layout_box_own_tracks).  Returns 0 or ENOMEM. */
static int
box_own_rooms(
	struct layout_tree *tree,
	struct layout_box *box,
	struct css_style *style)
{
	struct css_track *columns;
	struct css_track *rows;
	const struct css_track *auto_columns;
	const struct css_track *auto_rows;
	int column_room;
	int row_room;

	/* Room for the tracks the style has, one at least; layout_box_tracks_room makes more where the layout puts more in. */
	column_room = style->column_count;
	if (column_room < 1)
		column_room = 1;
	row_room = style->row_count;
	if (row_room < 1)
		row_room = 1;

	/* The templates' tracks. */
	columns = box_copy_tracks(tree, style->columns, style->column_count, column_room);
	if (columns == NULL)
		return ENOMEM;
	rows = box_copy_tracks(tree, style->rows, style->row_count, row_room);
	if (rows == NULL)
		return ENOMEM;

	/* The implicit tracks, as many as there are (the initial value is the static one, which no one writes). */
	auto_columns = style->auto_columns;
	if (style->auto_column_count > 0 && style->auto_columns != NULL && style->auto_columns != &css_intern_auto_track) {
		auto_columns = box_copy_tracks(tree, style->auto_columns, style->auto_column_count, style->auto_column_count);
		if (auto_columns == NULL)
			return ENOMEM;
	}
	auto_rows = style->auto_rows;
	if (style->auto_row_count > 0 && style->auto_rows != NULL && style->auto_rows != &css_intern_auto_track) {
		auto_rows = box_copy_tracks(tree, style->auto_rows, style->auto_row_count, style->auto_row_count);
		if (auto_rows == NULL)
			return ENOMEM;
	}

	/* The box and its style point at the copies. */
	box->own_columns = columns;
	box->own_rows = rows;
	box->own_column_room = column_room;
	box->own_row_room = row_room;
	style->columns = columns;
	style->rows = rows;
	style->auto_columns = auto_columns;
	style->auto_rows = auto_rows;

	/* Succeeded: no tree box's style points at a shared value any more. */
	return 0;
}

/*
 * Makes room for count tracks in a box's own copy of its template's columns
 * or rows.
 *
 * The tracks the style has stay.  A longer run comes from the tree's arena,
 * and the box and its style point at it, so a pointer taken into the old run
 * is taken again after this.  The box has copies of its own.  Returns 0 or
 * ENOMEM.
 */
int
layout_box_tracks_room(
	struct layout_tree *tree,
	struct layout_box *box,
	int columns,
	int count)
{
	struct css_style *style;
	struct css_track *tracks;
	const struct css_track *old;
	int held;
	int room;
	int used;

	/* No template keeps more tracks than this. */
	if (count > CSS_TRACKS)
		count = CSS_TRACKS;

	/* A run that holds them already stays. */
	held = box->own_row_room;
	if (columns)
		held = box->own_column_room;
	if (count <= held)
		return 0;

	/* Twice the room, or what is asked, so that a template that grows a little at a time is not copied at each step. */
	room = held * 2;
	if (room < count)
		room = count;
	if (room > CSS_TRACKS)
		room = CSS_TRACKS;

	/* The box's style and the tracks it has in the run. */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	old = box->own_rows;
	used = style->row_count;
	if (columns) {
		old = box->own_columns;
		used = style->column_count;
	}
	if (used > held)
		used = held;

	/* The longer run, holding them. */
	tracks = box_copy_tracks(tree, old, used, room);
	if (tracks == NULL)
		return ENOMEM;

	/* The box and its style point at it. */
	if (columns) {
		box->own_columns = tracks;
		box->own_column_room = room;
		style->columns = tracks;
	} else {
		box->own_rows = tracks;
		box->own_row_room = room;
		style->rows = tracks;
	}

	/* Succeeded: the run holds count tracks. */
	return 0;
}

/*
 * Makes a copy of a box's style that keeps its own tracks.
 *
 * The copy is made (by the caller) to be put back later with
 * layout_box_put_tracks; the tracks the layout writes are copied again here
 * so that a write in between does not reach the copy.
 */
int
layout_style_keep_tracks(
	struct layout_tree *tree,
	struct css_style *copy,
	const struct layout_box *box)
{
	struct css_track *columns;
	struct css_track *rows;
	int column_room;
	int row_room;

	/* A box with no copies of its own has tracks nobody writes: the copy may share them. */
	if (box->own_columns == NULL)
		return 0;

	/* The copy holds the tracks its style has, one at least. */
	column_room = copy->column_count;
	if (column_room < 1)
		column_room = 1;
	row_room = copy->row_count;
	if (row_room < 1)
		row_room = 1;

	/* The copy's templates' tracks are copies of the box's. */
	columns = box_copy_tracks(tree, box->own_columns, copy->column_count, column_room);
	if (columns == NULL)
		return ENOMEM;
	rows = box_copy_tracks(tree, box->own_rows, copy->row_count, row_room);
	if (rows == NULL)
		return ENOMEM;
	copy->columns = columns;
	copy->rows = rows;

	/* Succeeded: the copy holds the tracks as they are now. */
	return 0;
}

/*
 * Puts the tracks a kept copy holds back in the box's own copies.
 *
 * The box's style was copied over from the kept one, so it points at the
 * kept tracks; it points at the box's own copies again afterwards.
 */
int
layout_box_put_tracks(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *kept)
{
	struct css_style *style;

	/* A box with no copies of its own has nothing to put back. */
	if (box->own_columns == NULL)
		return 0;
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;

	/* The kept tracks go into the box's copies, whose room never shrinks (a kept copy that is the box's own is already there). */
	if (kept->columns != box->own_columns && kept->columns != NULL)
		memcpy(box->own_columns, kept->columns, (size_t)kept->column_count * sizeof(*box->own_columns));
	if (kept->rows != box->own_rows && kept->rows != NULL)
		memcpy(box->own_rows, kept->rows, (size_t)kept->row_count * sizeof(*box->own_rows));

	/* The style points at the box's copies. */
	style->columns = box->own_columns;
	style->rows = box->own_rows;
	return 0;
}

/*
 * Gives a copy of a box (made with *clone = *box) a copy of the box's style of its own, and own tracks where the
 * box has them: the layout writes the copy's, not the box's.  Returns 0 or ENOMEM.
 */
int
layout_style_clone(
	struct layout_tree *tree,
	struct layout_box *clone,
	const struct layout_box *box)
{
	struct css_style *copy;

	/* The style. */
	copy = wb_arena_alloc(&tree->arena, sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	*copy = *box->style;
	clone->own_style = copy;
	clone->style = copy;
	wb_stats_add(WB_STAT_LAYOUT_STYLES_OWNED_COUNT, 1);

	/* Tracks of its own when the box has them (the copy points at the box's until then). */
	if (box->own_columns == NULL)
		return 0;
	clone->own_columns = NULL;
	clone->own_rows = NULL;
	return box_own_rooms(tree, clone, copy);
}

/* Finds the box of the first HTML body element among a box's children, and in the boxes no node made (those a table root has around it). */
static const struct layout_box *
box_first_body(
	const struct layout_box *box)
{
	const struct layout_box *child;
	const struct layout_box *body;

	for (child = box->first_child; child != NULL; child = child->next) {
		body = NULL;
		if (child->node == NULL)
			body = box_first_body(child);
		else if (dom_element_is(child->node, DOM_NS_HTML, DOM_TAG_BODY))
			body = child;
		if (body != NULL)
			return body;
	}
	return NULL;
}

/*
 * Gives the root element's box the writing mode and direction of its first
 * body child, as HTML documents use them.
 * https://drafts.csswg.org/css-writing-modes-4/#principal-flow
 */
static int
box_root_flow(
	struct layout_tree *tree,
	struct layout_box *root)
{
	const struct layout_box *child;
	struct css_style *style;

	/* Containment on the root or body stops writing-mode and direction propagation. */
	if (layout_propagation_stopped(root))
		return 0;

	/* The first box of an HTML body element, if any. */
	child = box_first_body(root);
	if (child == NULL)
		return 0;

	/* Its flow is the root's. */
	style = layout_style_w(tree, root);
	if (style == NULL)
		return ENOMEM;
	style->writing_mode = child->style->writing_mode;
	style->writing_sideways = child->style->writing_sideways;
	style->direction = child->style->direction;
	return 0;
}

/* Tells whether an element is an <object> or <embed> whose content loaded: its children stay in the document only. */
int
layout_element_loaded_object(
	const struct dom_element *element)
{
	return element->ns == DOM_NS_HTML &&
	    (element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED) &&
	    element->child_context != NULL && element->child_load_seen &&
	    element->child_loaded_epoch == element->child_epoch;
}

/*
 * Tells whether an element is an <embed> with something to embed, which is a
 * box of 300 by 150 whatever comes of it, so that a load that failed leaves
 * the page as it was.
 */
int
layout_element_sized_embed(
	const struct dom_element *element)
{
	struct vm_string *source;

	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_EMBED)
		return 0;
	source = dom_attribute_ascii(element, "src");
	if (source == NULL || source->length == 0U)
		return 0;

	return 1;
}

/*
 * Tells whether the box of an element has no boxes of its children's: an
 * <img>, <video>, <audio>, <canvas>, <input>, <textarea>, <select>, <iframe>
 * and a loaded <object> (box_build_element makes them replaced; a replaced
 * <svg> or <object> is not told here, it is only known with the images).  An
 * element with display: contents makes no box of its own, so only an <iframe>
 * and a loaded <object> keep their children from it (contents is then not 0).
 */
int
layout_element_childless(
	const struct dom_element *element,
	int contents)
{
	if (layout_element_loaded_object(element))
		return 1;
	if (element->ns != DOM_NS_HTML)
		return 0;
	if (element->tag == DOM_TAG_IFRAME)
		return 1;
	if (contents)
		return 0;
	return element->tag == DOM_TAG_IMG || element->tag == DOM_TAG_VIDEO || element->tag == DOM_TAG_AUDIO ||
	    element->tag == DOM_TAG_CANVAS || element->tag == DOM_TAG_INPUT || element->tag == DOM_TAG_TEXTAREA ||
	    element->tag == DOM_TAG_SELECT;
}

/*
 * Tells whether the restyle walk leaves an element's children alone: those of an element whose box has no boxes of
 * its children's (layout_element_childless), but a list box's, whose options and optgroups give its rows their styles.
 */
int
layout_element_restyle_childless(
	const struct dom_element *element,
	int contents)
{
	if (!layout_element_childless(element, contents))
		return 0;
	return !(element->ns == DOM_NS_HTML && element->tag == DOM_TAG_SELECT && dom_select_list_rows((struct dom_element *)element) > 0);
}

/*
 * Makes an HTML button or fieldset of an inline-level display an inline block
 * (HTML's button and fieldset layouts), and an inline legend of a fieldset a
 * block, in place.
 */
void
layout_button_style(
	const struct dom_element *element,
	struct css_style *style)
{
	const struct dom_element *parent;

	if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_BUTTON || element->tag == DOM_TAG_FIELDSET) && style->display == CSS_DISPLAY_INLINE)
		style->display = CSS_DISPLAY_INLINE_BLOCK;

	/* A legend matters only in a fieldset. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_LEGEND)
		return;
	if (style->display != CSS_DISPLAY_INLINE && style->display != CSS_DISPLAY_INLINE_BLOCK)
		return;
	if (element->node.parent == NULL || element->node.parent->type != DOM_ELEMENT)
		return;
	parent = (const struct dom_element *)element->node.parent;
	if (parent->ns == DOM_NS_HTML && parent->tag == DOM_TAG_FIELDSET)
		style->display = CSS_DISPLAY_BLOCK;
}

/*
 * Finds the URL of the picture an element of a style shows in place of its
 * content: the style's content is one url(), with an alternative text or
 * not.  Returns NULL for any other content, and for an element that keeps
 * what it is whatever its content says (a control, a media element, a
 * canvas, a frame, a bar and a break).
 */
const struct vm_string *
layout_content_url(
	const struct dom_element *element,
	const struct css_style *style)
{
	const struct css_content *content;

	/* Only a list whose first item is a URL and whose other items are its alternative text. */
	if (style->content_kind != CSS_CONTENT_LIST || element->ns != DOM_NS_HTML)
		return NULL;
	content = style->content;
	if (content->count == 0 || content->items[0].kind != CSS_CONTENT_ITEM_URL)
		return NULL;
	if (content->count > 1 && !content->items[1].is_alt)
		return NULL;

	/* The elements that are laid out as what they are. */
	switch (element->tag) {
	case DOM_TAG_INPUT:
	case DOM_TAG_TEXTAREA:
	case DOM_TAG_SELECT:
	case DOM_TAG_BUTTON:
	case DOM_TAG_FIELDSET:
	case DOM_TAG_VIDEO:
	case DOM_TAG_AUDIO:
	case DOM_TAG_CANVAS:
	case DOM_TAG_IFRAME:
	case DOM_TAG_OBJECT:
	case DOM_TAG_EMBED:
	case DOM_TAG_PROGRESS:
	case DOM_TAG_METER:
	case DOM_TAG_BR:
	case DOM_TAG_WBR:
		return NULL;
	default:
		return content->items[0].text;
	}
}

/* Fills kind for an element of a style (box_build_element makes the box of it so). */
void
layout_kind_of(
	const struct dom_element *element,
	const struct css_style *style,
	int root,
	int imaged,
	struct layout_kind *kind)
{
	int control;

	/* The kind of box: blocks for every block-level display in this pass, inline otherwise. */
	kind->kind = LAYOUT_BLOCK;
	if (style->display == CSS_DISPLAY_INLINE)
		kind->kind = LAYOUT_INLINE;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BR)
		kind->kind = LAYOUT_LINE_BREAK;

	/* An <img>, a <video>, an <audio>, a <canvas>, or an <svg> or <object> whose data decoded as an image, is a replaced box. */
	kind->replaced = 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG)
		kind->replaced = 1;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_VIDEO)
		kind->replaced = 1;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_AUDIO)
		kind->replaced = 1;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_CANVAS)
		kind->replaced = 1;
	if (imaged)
		kind->replaced = 1;

	/* So is one whose content is a picture (the root stays the block of the page). */
	if (!root && layout_content_url(element, style) != NULL)
		kind->replaced = 1;
	if (kind->replaced && (kind->kind == LAYOUT_INLINE || style->display == CSS_DISPLAY_INLINE_BLOCK))
		kind->kind = LAYOUT_REPLACED;

	/*
	 * An <input> or a <textarea> is a replaced box too, drawn by the
	 * painting from its state: an atomic piece of its line when it is inline
	 * or an inline block, as the user agent's sheet makes it.  An image
	 * button that shows its picture is the picture's box, as an <img> is.
	 */
	kind->is_control = 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT && !imaged)
		kind->is_control = 1;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TEXTAREA)
		kind->is_control = 1;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_SELECT)
		kind->is_control = 1;

	/*
	 * A checkbox or a radio button whose appearance is none is not the
	 * theme's square: it is an empty box sized and drawn by its style alone,
	 * whose ::before and ::after boxes are its only content.
	 */
	kind->is_bare = 0;
	if (kind->is_control && style->appearance == CSS_APPEARANCE_NONE) {
		control = dom_control_kind(element);
		if (control == DOM_CONTROL_CHECKBOX || control == DOM_CONTROL_RADIO) {
			kind->is_control = 0;
			kind->is_bare = 1;
		}
	}
	if (kind->is_control) {
		kind->replaced = 1;
		if (kind->kind == LAYOUT_INLINE || style->display == CSS_DISPLAY_INLINE_BLOCK)
			kind->kind = LAYOUT_REPLACED;
	}

	/* An <iframe> or loaded <object>/<embed> is a replaced box of 300 by 150 pixels unless its style says otherwise; the paint list draws its document in its content box. */
	kind->is_iframe = element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME;
	kind->is_loaded_object = layout_element_loaded_object(element) || layout_element_sized_embed(element);
	if ((kind->is_iframe || kind->is_loaded_object) && !kind->replaced) {
		kind->replaced = 1;
		if (kind->kind == LAYOUT_INLINE || style->display == CSS_DISPLAY_INLINE_BLOCK)
			kind->kind = LAYOUT_REPLACED;
	}

	/* The root is a block. */
	if (root)
		kind->kind = LAYOUT_BLOCK;

	/* An inline block that is not replaced is a block placed as one piece of its line. */
	kind->atomic = 0;
	if (!root && kind->kind == LAYOUT_BLOCK && !kind->replaced && style->display == CSS_DISPLAY_INLINE_BLOCK)
		kind->atomic = 1;
	if (!root && kind->kind == LAYOUT_BLOCK && !kind->replaced && style->display == CSS_DISPLAY_INLINE_TABLE)
		kind->atomic = 1;
	if (!root && kind->kind == LAYOUT_BLOCK && !kind->replaced && style->display == CSS_DISPLAY_INLINE_GRID)
		kind->atomic = 1;
	if (!root && kind->kind == LAYOUT_BLOCK && !kind->replaced && style->display == CSS_DISPLAY_INLINE_FLEX)
		kind->atomic = 1;

	/* An absolutely positioned or fixed box is a block out of the flow (the root stays in it). */
	kind->out_of_flow = 0;
	if (!root && (style->position == CSS_POSITION_ABSOLUTE || style->position == CSS_POSITION_FIXED)) {
		kind->kind = LAYOUT_BLOCK;
		kind->out_of_flow = 1;
		kind->atomic = 0;
	}

	/* A float that is not out of the flow is a block beside the flow. */
	kind->floating = CSS_FLOAT_NONE;
	if (!root && !kind->out_of_flow && style->float_side != CSS_FLOAT_NONE) {
		kind->kind = LAYOUT_BLOCK;
		kind->floating = style->float_side;
		kind->atomic = 0;
	}

	/* A line break or a break opportunity is content of the line it is in, whatever its display, position or float ask for. */
	if (!root && element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_BR || element->tag == DOM_TAG_WBR)) {
		kind->kind = element->tag == DOM_TAG_BR ? LAYOUT_LINE_BREAK : LAYOUT_INLINE;
		kind->out_of_flow = 0;
		kind->floating = CSS_FLOAT_NONE;
		kind->atomic = 0;
	}
}

/*
 * Tells whether the build skips the content of an element of a style.
 *
 * parent_style is the one the element inherits from (NULL for the root, whose content is never skipped); the parent's box
 * is taken to be of it.
 */
int
layout_element_skips(
	const struct dom_element *element,
	const struct css_style *style,
	const struct css_style *parent_style)
{
	struct layout_kind kind;
	int item;
	int skips;

	/* The root, a box without content-visibility, and one without a box of its own skip nothing. */
	if (style->content_visibility == 0 || style->display == CSS_DISPLAY_CONTENTS || parent_style == NULL)
		return 0;

	/* Finds the kind of box the element would have, and whether it is an item of a flex or grid container. */
	layout_kind_of(element, style, 0, 0, &kind);
	item = !kind.out_of_flow && (parent_style->display == CSS_DISPLAY_FLEX || parent_style->display == CSS_DISPLAY_INLINE_FLEX ||
	    parent_style->display == CSS_DISPLAY_GRID || parent_style->display == CSS_DISPLAY_INLINE_GRID);

	/* Succeeded: whether that box's content is skipped. */
	skips = layout_skips_content(element, kind.kind, style, item);
	return skips;
}

/*
 * Tells whether an element is a closed details whose box, when it makes one of a style, has boxes for its first summary
 * alone.  A page's rule for ::details-content may show the content, so the pseudo-element's style is computed for a
 * details without the open attribute.  Returns 0, or the error of the computation.
 */
int
layout_details_closed(
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *style,
	int *closed)
{
	struct css_style *content;
	int error;

	/* Only a details that is not open, with a box of its own, can be. */
	*closed = 0;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_DETAILS || style->display == CSS_DISPLAY_CONTENTS)
		return 0;
	if (dom_attribute_ascii(element, "open") != NULL)
		return 0;

	/* The rules for its content say whether it is hidden (box_build_element). */
	error = box_details_style(css, element, style, &content);
	if (error != 0)
		return error;
	if (content != NULL)
		*closed = content->display == CSS_DISPLAY_NONE || content->content_visibility == 2;
	free(content);
	return 0;
}

/* Builds the box of an element under a box (the build of the children does it for each child; foreign.c, for the elements an svg's walk finds). */
int
layout_build_element(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent_style,
	struct layout_box *parent,
	int depth)
{
	return box_build_element(tree, css, element, parent_style, parent, depth);
}

/*
 * Forgets the last remembered sizes of an element whose box is made: all of them when a rendering update found it out of
 * the document, else that of each axis its style does not ask for with auto.
 */
static void
box_forget_size(
	struct dom_element *element,
	const struct css_style *style)
{
	int vertical;
	int axis;

	/* It left the document, and an update came before it was put back. */
	if (element->auto_left != 0U && element->auto_left != element->node.document->remember_count + 1U)
		element->auto_sized = 0;
	element->auto_left = 0;

	/* The style does not ask for the size (content-visibility auto asks for both). */
	if (style->content_visibility == 1)
		return;
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	for (axis = 0; axis < 2; axis++) {
		if (style->contain_intrinsic_auto[axis] == 0U)
			element->auto_sized &= (uint8_t)~(1U << (vertical ? 1 - axis : axis));
	}
}

/* Builds the box of an element (none for display: none) and of its children. */
static int
box_build_element(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent_style,
	struct layout_box *parent,
	int depth)
{
	struct css_style *style;
	struct css_style *content;
	struct dom_node *child;
	struct layout_box *box;
	struct layout_box *summary;
	struct layout_kind kinds;
	struct layout_svg_fo *foreign;
	struct layout_auto *listed;
	int listable;
	int skips;
	struct css_style *own;
	struct css_length auto_length;
	const struct css_style *thumb_parent;
	const struct img_bitmap *image;
	const struct vm_string *alt_attr;
	const struct vm_string *title_attr;
	const struct vm_string *alt_text;
	int64_t started;
	float unused_density;
	float image_density;
	float broken_flag;
	int image_looked;
	int img_broken;
	int broken_alt;
	int broken_replaced;
	int broken_quirks;
	int has_width;
	int has_height;
	int flex_grid_item;
	int inline_broken;
	int has_source;
	int writable;
	int out_of_flow;
	int ruby_text;
	int floating;
	int replaced;
	int is_control;
	int is_bare;
	int is_iframe;
	int is_loaded_object;
	int shows_document;
	int list_value;
	size_t saved_counter_floor;
	int saved_quote_depth;
	int saved_ordered;
	int saved_slotted;
	int sets_counter;
	size_t saved_read_mark;
	const struct layout_counter_read *read;
	int scoped_style;
	int atomic;
	int kind;
	int item;
	int error;

	/* What an svg's walk handed this element (whatever way the build goes on): taken at once, so that no other element gets it. */
	foreign = tree->foreign_next;
	tree->foreign_next = NULL;
	content = NULL;
	saved_counter_floor = 0;
	saved_quote_depth = 0;
	scoped_style = 0;

	/* Boxes past the depth limit are dropped. */
	if (depth > LAYOUT_ELEMENT_DEPTH_MAX)
		return 0;

	/* A block the previous tree made, with nothing changed in it, goes under its parent as it is. */
	if (tree->reuse != NULL && parent != NULL) {
		started = 0;
		if (tree->construct_profile)
			started = layout_profile_construct_start();
		box = layout_reuse_take(tree, css, element, parent, depth);
		if (tree->construct_profile)
			layout_profile_construct_add(LAYOUT_CONSTRUCT_REUSE, started);
		if (box != NULL) {
			/*
			 * Its own counters are set, and a list's count is where its items left it; those below it end in it (where
			 * they do not, the box is marked as ordered and not taken).
			 */
			box_counters_apply(tree, element, box->style, depth);
			box_list_end_give(tree, element, box, depth);
			box_counters_leave(tree, depth);

			/* The counter properties it just set again are of this box alone, but what holds it must be built to set them. */
			sets_counter = box_style_counts(box->style);
			if (sets_counter != 0)
				tree->ordered_content = 1;

			/* What holds it reads the counters it read. */
			for (read = box->counter_reads; read != NULL; read = read->next) {
				tree->counter_read = 1;
				box_counter_read_note(tree, read->name);
			}
			if (box->slotted)
				tree->slotted_content = 1;

			/* The marker it carried is that of the list item it was in, which may have none now, or give it to another block. */
			box_marker_drop(box);
			box_append(parent, box);
			return 0;
		}
	}

	/* Computes the style into a temporary (the box keeps its own copy). */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = layout_ahead_compute(tree->ahead, css, element, parent_style, style);
	if (error != 0) {
		free(style);
		return error;
	}

	/* Keep iframe descendants in the DOM without making parent-page boxes for them. */
	is_iframe = element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME;
	is_loaded_object = layout_element_loaded_object(element) || layout_element_sized_embed(element);
	shows_document = layout_element_loaded_object(element);

	/* display: none makes no box, for the element or its children (a table column neither, in this pass). */
	if (style->display == CSS_DISPLAY_NONE || style->display == CSS_DISPLAY_TABLE_COLUMN) {
		error = 0;
		if (style->display == CSS_DISPLAY_TABLE_COLUMN)
			error = box_table_column(tree, css, element, style, parent);
		free(style);

		/* A root that makes no box has no transition's tree either. */
		if (parent == NULL && tree->transition != NULL && tree->transition->show) {
			css_engine_forget_pseudo(css, element, CSS_PSEUDO_ELEMENT_VT_ROOT);
			box_transition_forget_names(css, element, tree->transition);
		}
		return error;
	}

	/* Tells whether this element's part of the tree reads or sets a counter apart from what the rest does. */
	saved_ordered = tree->ordered_content;
	tree->ordered_content = 0;

	/* Whether what is around it has a slot of a shadow tree. */
	saved_slotted = tree->slotted_content;

	/* The element's counters are set, in the order of the document, before anything of it or inside it. */
	box_counters_apply(tree, element, style, depth);
	list_value = tree->list_value;

	/* display: contents makes no box; those of its ::before, its ordinary children and its ::after go to the parent. */
	if (style->display == CSS_DISPLAY_CONTENTS && parent != NULL) {
		/* iframe descendants never represent fallback content, even without an iframe box. */
		error = 0;
		if (!is_iframe && !is_loaded_object)
			error = box_build_contents(tree, css, element, style, parent, depth);
		box_counters_leave(tree, depth);

		/* What holds the element counts its part, with its own counter properties. */
		sets_counter = box_style_counts(style);
		if (saved_ordered != 0 || sets_counter != 0)
			tree->ordered_content = 1;

		/* Reports whether the element's boxes were built. */
		free(style);
		return error;
	}

	/* Whether its box has one is told apart from that. */
	tree->slotted_content = 0;

	/* The counters the element's content reads are told apart from those read before it. */
	saved_read_mark = tree->read_mark;
	tree->read_mark = tree->read_count;

	/* A button whose display is inline-level is laid out as an inline block (HTML's button layout). */
	layout_button_style(element, style);

	/* The image of an <svg>, <img>, <object>, <embed>, or image button is looked up once before box classification. */
	image = NULL;
	image_density = 1.0f;
	image_looked = 0;
	img_broken = 0;
	if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG && tree->image_lookup != NULL) {
		started = 0;
		if (tree->construct_profile)
			started = layout_profile_construct_start();
		image = tree->image_lookup(tree->image_context, css, element, style, 0, &unused_density);
		if (tree->construct_profile)
			layout_profile_construct_add(LAYOUT_CONSTRUCT_IMAGE, started);
	}
	/* An object or embed that shows a document shows that, not the picture a URL of its own would give. */
	if (element->ns == DOM_NS_HTML && tree->image_lookup != NULL && !shows_document &&
	    (element->tag == DOM_TAG_IMG || element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED ||
	    (element->tag == DOM_TAG_INPUT && dom_input_type(element) == DOM_INPUT_IMAGE))) {
		started = 0;
		if (tree->construct_profile)
			started = layout_profile_construct_start();
		if (element->tag == DOM_TAG_IMG) {
			image = tree->image_lookup(tree->image_context, css, element, style, 0, &image_density);
			image_looked = 1;
		} else {
			image = tree->image_lookup(tree->image_context, css, element, style, 0, &unused_density);
		}
		if (tree->construct_profile)
			layout_profile_construct_add(LAYOUT_CONSTRUCT_IMAGE, started);

		/* Only an HTML <img> whose picture lookup returned NULL queries broken state. */
		if (element->tag == DOM_TAG_IMG && image == NULL) {
			broken_flag = 0.0f;
			(void)tree->image_lookup(tree->image_context, css, element, style, LAYOUT_IMAGE_BROKEN, &broken_flag);
			if (broken_flag > 0.0f)
				img_broken = 1;
		}
	}

	/* A foreignObject an svg's walk found is an absolute block, placed and scaled by what the svg's layout gives it. */
	if (foreign != NULL && element->ns == DOM_NS_SVG && element->tag == DOM_TAG_FOREIGNOBJECT)
		layout_svg_foreign_style(style, foreign);
	else
		foreign = NULL;

	/* What kind of box it makes and how it stands. */
	layout_kind_of(element, style, parent == NULL, image != NULL, &kinds);
	kind = kinds.kind;
	replaced = kinds.replaced;
	is_control = kinds.is_control;
	is_bare = kinds.is_bare;
	atomic = kinds.atomic;
	out_of_flow = kinds.out_of_flow;
	floating = kinds.floating;

	/* Classifies a broken HTML <img> into an alt-text block or a broken replaced box. */
	broken_alt = 0;
	broken_replaced = 0;
	broken_quirks = 0;
	has_width = 0;
	has_height = 0;
	inline_broken = 0;
	alt_text = NULL;
	if (img_broken != 0) {
		alt_attr = dom_attribute_ascii(element, "alt");
		title_attr = NULL;
		if (alt_attr == NULL)
			title_attr = dom_attribute_ascii(element, "title");
		alt_text = alt_attr != NULL ? alt_attr : title_attr;
		if (tree->document != NULL && tree->document->quirks == DOM_QUIRKS)
			broken_quirks = 1;
		if (style->width.unit != CSS_UNIT_AUTO)
			has_width = 1;
		if (style->height.unit != CSS_UNIT_AUTO)
			has_height = 1;
		flex_grid_item = 0;
		if (parent != NULL && !out_of_flow &&
		    (parent->style->display == CSS_DISPLAY_FLEX || parent->style->display == CSS_DISPLAY_INLINE_FLEX ||
		     parent->style->display == CSS_DISPLAY_GRID || parent->style->display == CSS_DISPLAY_INLINE_GRID))
			flex_grid_item = 1;
		if (style->display == CSS_DISPLAY_INLINE && !out_of_flow && floating == CSS_FLOAT_NONE && !flex_grid_item && parent != NULL)
			inline_broken = 1;

		/* Non-empty fallback text builds a non-replaced block, except sized inline images without alt. */
		if (alt_text != NULL && alt_text->length != 0) {
			if (alt_attr == NULL && inline_broken &&
			    ((has_width && has_height) || (broken_quirks && (has_width || has_height)))) {
				broken_replaced = 1;
			} else {
				broken_alt = 1;
				replaced = 0;
				kind = LAYOUT_BLOCK;
				if (parent != NULL && !out_of_flow && floating == CSS_FLOAT_NONE && !flex_grid_item &&
				    (style->display == CSS_DISPLAY_INLINE || style->display == CSS_DISPLAY_INLINE_BLOCK ||
				     style->display == CSS_DISPLAY_INLINE_TABLE || style->display == CSS_DISPLAY_INLINE_GRID ||
				     style->display == CSS_DISPLAY_INLINE_FLEX))
					atomic = 1;
			}
		} else if (alt_attr == NULL) {
			/* Without alt or title, an image with a source keeps its replaced box with a 16px broken icon. */
			has_source = box_img_has_source(element, style);
			if (has_source != 0)
				broken_replaced = 1;
		}
	}

	/* A ruby's annotation is an atomic block that its base's line places. */
	ruby_text = 0;
	if (style->ruby == CSS_RUBY_TEXT && kind == LAYOUT_INLINE && !out_of_flow && floating == CSS_FLOAT_NONE &&
	    parent != NULL && parent->kind == LAYOUT_INLINE && parent->style->ruby == CSS_RUBY_CONTAINER) {
		ruby_text = 1;
		kind = LAYOUT_BLOCK;
		atomic = 1;
	}

	/*
	 * Makes the box and places it in the tree.  The computed style is kept
	 * until the children are built: they inherit from it (with the button's
	 * change), not from the box's copy, whose shared values are the tree's own
	 * and whose anchor functions are resolved.
	 */
	started = 0;
	if (tree->construct_profile)
		started = layout_profile_construct_start();
	writable = box_writable(style, &element->node, parent, replaced, out_of_flow, floating, atomic);
	if (broken_alt != 0)
		writable = LAYOUT_WRITABLE_YES;
	box = box_new(tree, kind, &element->node, style, writable);
	if (box == NULL) {
		error = ENOMEM;
		goto done;
	}
	layout_reuse_expand(tree, &element->node);
	if (tree->construct_profile)
		layout_profile_construct_add(LAYOUT_CONSTRUCT_BOX, started);
	box->out_of_flow = out_of_flow;
	box->floating = floating;
	box->atomic = atomic;
	box->svg_fo = foreign;

	/* An element a shown view transition captured paints as one while it is shown, whatever name it has by then. */
	if (tree->transition != NULL && tree->transition->show && box->style->transform_3d &&
	    layout_transition_captured(tree->transition, &element->node)) {
		own = layout_style_w(tree, box);
		if (own == NULL) {
			error = ENOMEM;
			goto done;
		}
		own->transform_3d = 0;
	}

	/* Adjusts the writable style copy of a broken image with alternative text. */
	if (broken_alt != 0) {
		box->broken = (unsigned char)(broken_quirks ? 2 : 1);
		own = layout_style_w(tree, box);
		if (own == NULL) {
			error = ENOMEM;
			goto done;
		}
		if (inline_broken && !broken_quirks) {
			/* Inline broken images in standards mode size to their icon and text. */
			auto_length.value = 0.0f;
			auto_length.offset = 0.0f;
			auto_length.unit = CSS_UNIT_AUTO;
			own->width = auto_length;
			own->height = auto_length;
			own->aspect_ratio = 0.0f;
			own->aspect_auto = 0;
		} else if (inline_broken && broken_quirks && (has_width || has_height)) {
			/* Quirks-mode inline broken images keep dimensions, square a lone side, and use bottom-edge baseline. */
			if (has_width && !has_height) {
				if (own->width.unit == CSS_UNIT_PX) {
					own->height = own->width;
				} else {
					own->aspect_ratio = 1.0f;
					own->aspect_auto = 0;
				}
			} else if (has_height && !has_width) {
				if (own->height.unit == CSS_UNIT_PX) {
					own->width = own->height;
				} else {
					own->aspect_ratio = 1.0f;
					own->aspect_auto = 0;
				}
			}
			/* The clip a picture has from the default style gives way too: a clipped box would stand on its text. */
			if (own->overflow_x == CSS_OVERFLOW_VISIBLE || own->overflow_x == CSS_OVERFLOW_CLIP)
				own->overflow_x = CSS_OVERFLOW_HIDDEN;
			if (own->overflow_y == CSS_OVERFLOW_VISIBLE || own->overflow_y == CSS_OVERFLOW_CLIP)
				own->overflow_y = CSS_OVERFLOW_HIDDEN;
		} else if (!inline_broken) {
			/* Non-inline broken images keep dimensions and clip overflow without altering inline-block baselines. */
			if (own->overflow_x == CSS_OVERFLOW_VISIBLE)
				own->overflow_x = CSS_OVERFLOW_CLIP;
			if (own->overflow_y == CSS_OVERFLOW_VISIBLE)
				own->overflow_y = CSS_OVERFLOW_CLIP;
		}
	}

	/* An annotation's box takes the style of its atomic block, in its own copy. */
	if (ruby_text) {
		own = layout_style_w(tree, box);
		if (own == NULL) {
			error = ENOMEM;
			goto done;
		}
		layout_ruby_text_style(own);
		box->ruby_text = 1;
	}

	/* A replaced box shows its element's image (the one found above, or looked up now), and has no children. */
	if (replaced && !is_control) {
		box->replaced = 1;
		if (image_looked != 0) {
			box->image = image;
			box->image_density = image_density;
		} else if (image != NULL) {
			box->image = image;
		} else if (tree->image_lookup != NULL && !is_loaded_object &&
			 !(element->ns == DOM_NS_HTML && element->tag == DOM_TAG_AUDIO)) {
			started = 0;
			if (tree->construct_profile)
				started = layout_profile_construct_start();
			box->image = tree->image_lookup(tree->image_context, css, element, box->style, 0, &box->image_density);
			if (tree->construct_profile)
				layout_profile_construct_add(LAYOUT_CONSTRUCT_IMAGE, started);
		}
		if (broken_replaced != 0) {
			box->broken = (unsigned char)(broken_quirks ? 2 : 1);
			box->natural_width = layout_from_px(16.0f * box->style->zoom_eff);
			box->natural_height = layout_from_px(16.0f * box->style->zoom_eff);
		}
	}

	/* A control's box has the natural size of its text and attributes instead. */
	if (is_control) {
		box->replaced = 1;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_SELECT && dom_select_list_rows(element) > 0) {
			error = layout_list_rows_build(tree, css, element, style, box);
			if (error != 0)
				goto done;
		}

		/* A slider's track and thumb that rules name have boxes of their own, which its size needs. */
		if (style->pseudo_elements != 0) {
			error = box_control_part(tree, css, element, style, style, box, CSS_PSEUDO_ELEMENT_SLIDER_TRACK, &box->range_track);
			if (error != 0)
				goto done;

			/* The thumb is the track's child: it inherits from the track when rules name one, and from the slider when none do. */
			thumb_parent = style;
			if (box->range_track != NULL)
				thumb_parent = box->range_track->style;
			error = box_control_part(tree, css, element, style, thumb_parent, box, CSS_PSEUDO_ELEMENT_SLIDER_THUMB, &box->range_thumb);
			if (error != 0)
				goto done;

			/* A placeholder that rules name has a style of its own, which the painting reads. */
			error = box_control_part(tree, css, element, style, style, box, CSS_PSEUDO_ELEMENT_PLACEHOLDER, &box->placeholder);
			if (error != 0)
				goto done;

			/* So does a date input's picker indicator, which its size needs. */
			error = box_control_part(tree, css, element, style, style, box, CSS_PSEUDO_ELEMENT_CALENDAR_PICKER, &box->picker_icon);
			if (error != 0)
				goto done;
		}
		error = layout_control_measure(tree, box);
		if (error != 0)
			goto done;
	}

	if ((is_iframe || is_loaded_object) && replaced && !is_control && box->image == NULL) {
		box->replaced = 1;
		box->natural_width = layout_from_px(300.0f * box->style->zoom_eff);
		box->natural_height = layout_from_px(150.0f * box->style->zoom_eff);
		box->has_baseline = 0;

		/* An SVG document tells its own size instead, as a picture of it in an <img> would. */
		if (is_loaded_object && element->child_shape != NULL && element->child_shape->vector)
			box->shape = element->child_shape;
	}

	/* The box goes under its parent (after the ::backdrop of an element in the top layer), or is the root. */
	if (parent == NULL) {
		tree->root = box;
	} else {
		error = box_build_backdrop(tree, css, element, style, parent);
		if (error != 0)
			goto done;
		box_append(parent, box);
	}

	/* A list item's ::marker comes before all else in it: its content's counters and quotes are those of this place. */
	started = 0;
	if (tree->construct_profile)
		started = layout_profile_construct_start();
	error = box_marker_pseudo(tree, css, element, box);
	if (tree->construct_profile)
		layout_profile_construct_add(LAYOUT_CONSTRUCT_PSEUDO, started);
	if (error != 0)
		goto done;

	/* A line break and a break opportunity have no boxes below them, whatever a script put in the element or a rule generates there. */
	if (kind == LAYOUT_LINE_BREAK || (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_WBR)) {
		error = 0;
		goto done;
	}

	/* A broken <img> with alternative text builds its anonymous icon and text children without DOM children or pseudos. */
	if (broken_alt != 0) {
		css_engine_forget_pseudo(css, element, CSS_PSEUDO_ELEMENT_BEFORE);
		css_engine_forget_pseudo(css, element, CSS_PSEUDO_ELEMENT_AFTER);
		error = box_build_broken_alt(tree, box, style, alt_text);
		if (error == 0)
			error = box_fix_children(tree, box);
		goto done;
	}

	/* The content of a box with content-visibility hidden, or auto while it is far from the viewport, is skipped: the box has no children, as if it were size-contained. */
	item = parent != NULL && !out_of_flow && (parent->style->display == CSS_DISPLAY_FLEX || parent->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    parent->style->display == CSS_DISPLAY_GRID || parent->style->display == CSS_DISPLAY_INLINE_GRID);
	listable = 0;
	if (element->auto_sized != 0U)
		box_forget_size(element, box->style);
	if (parent != NULL && box->style->content_visibility != 2)
		listable = layout_skippable(kind, box->style, item);
	if (listable) {
		/* Lists a box for the page to remember its size and to judge one of content-visibility auto, and marks it where its content is skipped now. */
		listed = wb_arena_zalloc(&tree->arena, sizeof(*listed));
		if (listed == NULL) {
			error = ENOMEM;
			goto done;
		}
		listed->box = box;
		if (tree->auto_last != NULL)
			tree->auto_last->next = listed;
		else
			tree->auto_first = listed;
		tree->auto_last = listed;
		box->auto_skipped = (unsigned char)layout_auto_skips(element, box->style);
	}

	/* A control's natural size is its text's until size containment takes it away. */
	if (is_control)
		layout_control_contain(box);

	/* A loaded object or iframe keeps fallback children only in the DOM; an svg's picture has boxes only for the HTML in its foreignObject elements. */
	if (replaced || is_iframe || is_loaded_object) {
		/* Nor has it the boxes of a ::before and an ::after, which rules may name. */
		css_engine_forget_pseudo(css, element, CSS_PSEUDO_ELEMENT_BEFORE);
		css_engine_forget_pseudo(css, element, CSS_PSEUDO_ELEMENT_AFTER);
		error = 0;
		if (replaced && box->image != NULL && element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG) {
			error = layout_svg_foreign_build(tree, css, element, style, box, depth);
		}
		goto done;
	}

	skips = layout_skips_content(element, kind, box->style, item);
	if (skips && parent != NULL) {
		if (!tree->unskip) {
			error = 0;
			goto done;
		}
		box->unskipped = 1;
	}

	/* The styles of the root's descendants are computed ahead, before anything of theirs is asked for. */
	if (parent == NULL && !is_bare) {
		started = 0;
		if (tree->construct_profile)
			started = layout_profile_construct_start();
		layout_ahead_run(tree->ahead, element, style, depth + 1);
		if (tree->construct_profile)
			layout_profile_construct_add(LAYOUT_CONSTRUCT_AHEAD, started);
	}

	/* Style containment scopes counter mutations and quote depth to the box's subtree. */
	if ((layout_containment(box) & 8U) != 0U) {
		saved_counter_floor = tree->counter_floor;
		saved_quote_depth = tree->quote_depth;
		tree->counter_floor = tree->counter_count;
		scoped_style = 1;
	}

	/* The ::before box, the children, the ::after box, then the fix-ups a block needs. */
	started = 0;
	if (tree->construct_profile)
		started = layout_profile_construct_start();
	error = box_build_pseudo(tree, css, element, box->style, box, CSS_PSEUDO_ELEMENT_BEFORE, depth);
	if (tree->construct_profile)
		layout_profile_construct_add(LAYOUT_CONSTRUCT_PSEUDO, started);
	if (error == 0)
		error = box_details_style(css, element, box->style, &content);
	if (error != 0)
		goto done;
	if (!is_bare && content != NULL && (content->display == CSS_DISPLAY_NONE || (content->content_visibility == 2 && !tree->unskip))) {
		/* A details element whose ::details-content hides its content (a closed one, by the user agent's sheet) has boxes only for its first summary. */
		for (child = element->node.first_child; child != NULL; child = child->next) {
			if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_SUMMARY)) {
				error = box_build_child(tree, css, child, style, box, depth + 1);
				break;
			}
		}
		if (error != 0)
			goto done;
	} else if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_PROGRESS || element->tag == DOM_TAG_METER)) {
		/* A progress bar or a meter has the boxes of its bar in place of its children's, which are for a browser without it. */
		error = box_build_gauge(tree, css, element, box);
		if (error != 0)
			goto done;
	} else if (!is_bare) {
		error = box_build_children(tree, css, &element->node, style, box, depth + 1);
		if (error != 0)
			goto done;
	}
	summary = NULL;
	if (!is_bare) {
		error = box_details_summary(tree, element, box, &summary);
		if (error != 0)
			goto done;
		error = box_optgroup_label(tree, element, box);
		if (error != 0)
			goto done;
	}
	started = 0;
	if (tree->construct_profile)
		started = layout_profile_construct_start();
	error = box_details_content(tree, box, content, summary);
	if (error == 0)
		error = box_build_pseudo(tree, css, element, box->style, box, CSS_PSEUDO_ELEMENT_AFTER, depth);
	if (error == 0)
		error = box_first_letter(tree, css, element, box);
	if (error == 0)
		error = box_first_line(tree, css, element, box);
	if (tree->construct_profile)
		layout_profile_construct_add(LAYOUT_CONSTRUCT_PSEUDO, started);
	if (error != 0)
		goto done;

	/* The root element of a page with a view transition on show has the transition's tree. */
	if (parent == NULL && tree->transition != NULL && tree->transition->show) {
		error = box_build_transition(tree, css, element, box);
		if (error != 0)
			goto done;
	}
	/* An inline list item's marker starts its content. */
	error = box_inline_marker(tree, box, list_value);
	if (error != 0)
		goto done;

	started = 0;
	if (tree->construct_profile)
		started = layout_profile_construct_start();
	error = box_fix_children(tree, box);
	if (tree->construct_profile)
		layout_profile_construct_add(LAYOUT_CONSTRUCT_FIX, started);
	if (error != 0)
		goto done;

done:
	/* The counters the element's descendants made go out of scope; a list's count is kept with its box; a list item's number is its own again. */
	box_counters_leave(tree, depth);
	if (scoped_style) {
		tree->counter_floor = saved_counter_floor;
		tree->quote_depth = saved_quote_depth;
	}
	if (error == 0 && box != NULL)
		box_list_end_take(tree, element, box, depth);

	/* The box keeps whether its own part set a counter or moved a quote (its own counter properties are set again when it is taken). */
	if (box != NULL) {
		box->ordered = tree->ordered_content;
		box->slotted = tree->slotted_content;
	}

	/* The box keeps what its content read, and what holds the element reads it too. */
	if (box != NULL &&
	    error == 0 &&
	    !box->ordered)
		box_counter_reads_keep(tree, box);
	box_counter_reads_give(tree, saved_read_mark);

	/* What holds the element has its slots. */
	if (saved_slotted)
		tree->slotted_content = 1;

	/* What holds the element counts its part, with its own counter properties. */
	sets_counter = box_style_counts(style);
	if (saved_ordered != 0 || sets_counter != 0)
		tree->ordered_content = 1;

	/* A list item's number is its own again. */
	if (css_style_list_item(style))
		tree->list_value = list_value;

	/* The computed styles are not needed once the children are built. */
	free(content);
	free(style);

	/* Reports whether the element's boxes were built. */
	return error;
}

/*
 * Gives the first letter of a block container its ::first-letter style: the letter (with the punctuation around it) goes
 * into a box of the pseudo-element, inline or floating, before the rest of its text.
 */
static int
box_first_letter(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *box)
{
	int done;
	int error;

	/* Only a block container some rule gives a ::first-letter; an inline block is one too. */
	if ((box->style->pseudo_elements & (1 << CSS_PSEUDO_ELEMENT_FIRST_LETTER)) == 0 || box->kind != LAYOUT_BLOCK ||
	    box->replaced || box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* Succeeded or not: the letter is split off where the text starts. */
	done = 0;
	error = box_first_letter_in(tree, css, element, box, 0, &done);
	return error;
}

/* Keeps the ::first-line style of a block container for its first line. */
static int
box_first_line(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *box)
{
	struct css_style *style;
	struct css_style *kept;
	int error;

	if ((box->style->pseudo_elements & (1 << CSS_PSEUDO_ELEMENT_FIRST_LINE)) == 0 || box->kind != LAYOUT_BLOCK || box->replaced)
		return 0;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = css_engine_compute_pseudo(css, element, CSS_PSEUDO_ELEMENT_FIRST_LINE, box->style, style);
	if (error == 0) {
		kept = wb_arena_alloc(&tree->arena, sizeof(*kept));
		if (kept == NULL) {
			error = ENOMEM;
		} else {
			memcpy(kept, style, sizeof(*kept));

			/* The tracks, filters and shadows of a ::first-line style are never read, and the tree must not point at the engine's shared values. */
			kept->columns = NULL;
			kept->column_count = 0;
			kept->rows = NULL;
			kept->row_count = 0;
			kept->auto_columns = NULL;
			kept->auto_column_count = 0;
			kept->auto_rows = NULL;
			kept->auto_row_count = 0;
			kept->filters = NULL;
			kept->filter_count = 0;
			kept->transform_ops = NULL;
			kept->transform_op_count = 0;
			kept->backdrop_filters = NULL;
			kept->backdrop_filter_count = 0;
			kept->shadows = NULL;
			kept->shadow_count = 0;
			kept->background_more = NULL;
			kept->mask_more = NULL;
			kept->offset_path = NULL;
			box->first_line_style = kept;
			box_mark_first_line(tree, box);
		}
	}
	free(style);
	return error;
}

/* Keeps the ::marker style of a list item that a ::marker rule applies to; without one the marker takes the item's own style. */
static int
box_marker_pseudo(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *box)
{
	struct css_style *style;
	struct css_style *kept;
	int error;

	if (element == NULL || !css_style_list_item(box->style) ||
	    (box->style->pseudo_elements & (1 << CSS_PSEUDO_ELEMENT_MARKER)) == 0)
		return 0;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = css_engine_compute_pseudo(css, element, CSS_PSEUDO_ELEMENT_MARKER, box->style, style);
	if (error == 0) {
		kept = wb_arena_alloc(&tree->arena, sizeof(*kept));
		if (kept == NULL) {
			error = ENOMEM;
		} else {
			memcpy(kept, style, sizeof(*kept));

			/* The marker reads its font and color alone, and the tree must not point at the engine's shared values. */
			kept->columns = NULL;
			kept->column_count = 0;
			kept->rows = NULL;
			kept->row_count = 0;
			kept->auto_columns = NULL;
			kept->auto_column_count = 0;
			kept->auto_rows = NULL;
			kept->auto_row_count = 0;
			kept->filters = NULL;
			kept->filter_count = 0;
			kept->transform_ops = NULL;
			kept->transform_op_count = 0;
			kept->backdrop_filters = NULL;
			kept->backdrop_filter_count = 0;
			kept->shadows = NULL;
			kept->shadow_count = 0;
			kept->background_more = NULL;
			kept->mask_more = NULL;
			kept->offset_path = NULL;
			box->marker_style = kept;
		}
	}

	/* content: none, or a list of what to write, stands in place of the list style's marker. */
	if (error == 0 && (style->content_none || style->content_kind == CSS_CONTENT_LIST))
		error = box_marker_content(tree, element, box, style);
	free(style);
	return error;
}

/*
 * Works out what a list item's ::marker content writes and keeps it with the
 * box: nothing for none or an empty list, the characters of the items, or the
 * picture of a url() with nothing but spaces beside it (a url() among other
 * text shows the text alone).  Returns 0, or ENOMEM.
 */
static int
box_marker_content(
	struct layout_tree *tree,
	const struct dom_element *element,
	struct layout_box *box,
	const struct css_style *marker)
{
	struct layout_marker_content *made;
	const struct css_content_item *item;
	struct vm_string *url;
	struct wb_units text;
	uint16_t *units;
	float density;
	size_t index;
	int blank;
	int error;

	/* Kept with the box, in the tree's arena: the engine's values may end before a box taken into a later tree. */
	made = wb_arena_zalloc(&tree->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	box->marker_content = made;

	/* none writes nothing. */
	if (marker->content_none)
		return 0;

	/* The items in order (the alternative text is not drawn). */
	wb_units_init(&text);
	url = NULL;
	density = 1.0f;
	error = 0;
	for (index = 0; index < marker->content->count && error == 0; index++) {
		item = &marker->content->items[index];
		if (item->is_alt)
			continue;
		if (item->kind == CSS_CONTENT_ITEM_URL) {
			url = item->text;
			density = item->density;
			continue;
		}
		error = box_content_item_text(tree, element, marker, item, &text);
	}

	/* A picture takes the place of the characters when only spaces stand with it. */
	blank = 1;
	for (index = 0; index < text.length; index++) {
		if (text.data[index] != 0x20U)
			blank = 0;
	}
	if (error == 0 && url != NULL && blank) {
		made->url = url;
		made->density = density;
		made->spaced = text.length != 0;
	} else if (error == 0 && text.length != 0) {
		units = wb_arena_alloc(&tree->arena, text.length * sizeof(uint16_t));
		if (units == NULL) {
			error = ENOMEM;
		} else {
			memcpy(units, text.data, text.length * sizeof(uint16_t));
			made->text = units;
			made->length = text.length;
		}
	}
	wb_units_release(&text);
	return error;
}

/*
 * Builds the boxes inside a progress bar's or a meter's box: one around the bar, the bar, and the value in it, as long
 * as the value's share of the bar.  They are boxes of the tree, which the layout and the painting take as any other.  A
 * progress bar with the theme's look has none: the painting draws it.
 */
static int
box_build_gauge(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *box)
{
	/* The pseudo-element of a meter's value, by how good it is (DOM_METER_*). */
	static const int values[3] = {
		CSS_PSEUDO_ELEMENT_METER_OPTIMUM, CSS_PSEUDO_ELEMENT_METER_SUBOPTIMUM, CSS_PSEUDO_ELEMENT_METER_WORST
	};
	struct layout_box *inner;
	struct layout_box *bar;
	struct layout_box *value;
	int outer_pseudo;
	int bar_pseudo;
	int value_pseudo;
	int range;
	int error;

	/* A progress bar with the theme's look has no boxes: the painting draws it. */
	if (element->tag == DOM_TAG_PROGRESS && box->style->native_look)
		return 0;

	/* Picks the pseudo-elements: a progress bar's, or a meter's with the value its range calls for. */
	if (element->tag == DOM_TAG_PROGRESS) {
		outer_pseudo = CSS_PSEUDO_ELEMENT_PROGRESS_INNER;
		bar_pseudo = CSS_PSEUDO_ELEMENT_PROGRESS_BAR;
		value_pseudo = CSS_PSEUDO_ELEMENT_PROGRESS_VALUE;
	} else {
		(void)dom_meter_position(element, &range);
		outer_pseudo = CSS_PSEUDO_ELEMENT_METER_INNER;
		bar_pseudo = CSS_PSEUDO_ELEMENT_METER_BAR;
		value_pseudo = values[range];
	}

	/* Builds the box around the bar. */
	bar = NULL;
	error = box_gauge_part(tree, css, element, box, outer_pseudo, &inner);
	if (error != 0)
		return error;

	/* Rules may take it out, and the bar and the value with it. */
	if (inner == NULL)
		return 0;

	/* Builds the bar in it. */
	error = box_gauge_part(tree, css, element, inner, bar_pseudo, &bar);
	if (error != 0)
		return error;

	/* Builds the value in the bar, when the rules keep the bar, and gives the bar the fix-ups any block needs. */
	if (bar != NULL) {
		error = box_gauge_part(tree, css, element, bar, value_pseudo, &value);
		if (error != 0)
			return error;
		error = box_fix_children(tree, bar);
		if (error != 0)
			return error;
	}

	/* Gives the box around the bar the same fix-ups, after what is in it. */
	error = box_fix_children(tree, inner);
	if (error != 0)
		return error;

	/* Succeeded: the boxes are under the bar's or meter's box. */
	return 0;
}

/*
 * Makes the box of a pseudo-element inside a progress bar or a meter, or of a first letter, under the box it inherits
 * from, in *out (NULL when the rules take it out).
 */
static int
box_gauge_part(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *parent,
	int pseudo,
	struct layout_box **out)
{
	struct css_style *style;
	struct layout_box *part;
	int out_of_flow;
	int floating;
	int in_flow;
	int atomic;
	int writable;
	int kind;
	int error;

	/* Allocates room for the style. */
	*out = NULL;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;

	/* Computes its style, inherited from the box it is in. */
	error = css_engine_compute_pseudo(css, element, pseudo, parent->style, style);
	if (error != 0) {
		free(style);
		return error;
	}

	/* A first letter is inline or floats, whatever its display and position. */
	if (pseudo == CSS_PSEUDO_ELEMENT_FIRST_LETTER) {
		style->display = CSS_DISPLAY_INLINE;
		if (style->float_side != CSS_FLOAT_NONE)
			style->display = CSS_DISPLAY_BLOCK;
		style->position = CSS_POSITION_STATIC;
	}

	/* One the rules take out has no box, nor what is in it. */
	if (style->display == CSS_DISPLAY_NONE || style->display == CSS_DISPLAY_CONTENTS) {
		free(style);
		return 0;
	}

	/* Notes whether it is taken out of the flow of its parent. */
	out_of_flow = 0;
	if (style->position == CSS_POSITION_ABSOLUTE || style->position == CSS_POSITION_FIXED)
		out_of_flow = 1;

	/* One out of the flow does not float. */
	floating = CSS_FLOAT_NONE;
	if (!out_of_flow)
		floating = style->float_side;

	/* Notes whether it stands in its parent's flow, and whether it does as one inline thing. */
	in_flow = 0;
	if (!out_of_flow && floating == CSS_FLOAT_NONE)
		in_flow = 1;
	atomic = 0;
	if (in_flow &&
	    (style->display == CSS_DISPLAY_INLINE_BLOCK ||
	     style->display == CSS_DISPLAY_INLINE_FLEX ||
	     style->display == CSS_DISPLAY_INLINE_GRID))
		atomic = 1;

	/* An inline one in the flow is an inline box, any other a block. */
	kind = LAYOUT_BLOCK;
	if (style->display == CSS_DISPLAY_INLINE && in_flow)
		kind = LAYOUT_INLINE;

	/* Makes the box, as an element's of its style would be made. */
	writable = box_writable(style, NULL, parent, 0, out_of_flow, floating, atomic);
	part = box_new(tree, kind, NULL, style, writable);
	free(style);
	if (part == NULL)
		return ENOMEM;
	part->pseudo = pseudo;
	part->out_of_flow = out_of_flow;
	part->floating = floating;
	part->atomic = atomic;
	box_append(parent, part);
	*out = part;

	/* Succeeded: the part is under its parent. */
	return 0;
}

/*
 * Makes the box of a part of a control that some rule names (pseudo: a slider's track or thumb, a field's placeholder),
 * in *out: it inherits from parent (the control's style, or for a thumb the track's), hangs from the control's box and is
 * in no list of children, as the control's painting draws it itself.
 */
static int
box_control_part(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *style,
	const struct css_style *parent,
	struct layout_box *box,
	int pseudo,
	const struct layout_box **out)
{
	struct css_style *own;
	struct layout_box *part;
	int error;

	/* Only one some rule names (the cascade marks the controls that have the part). */
	if ((style->pseudo_elements & (1 << pseudo)) == 0)
		return 0;

	/* Its style, inherited from its parent's. */
	own = malloc(sizeof(*own));
	if (own == NULL)
		return ENOMEM;
	error = css_engine_compute_pseudo(css, element, pseudo, parent, own);
	if (error != 0) {
		free(own);
		return error;
	}

	/* Both are blocks, unless the rules take them out. */
	if (own->display != CSS_DISPLAY_NONE)
		own->display = CSS_DISPLAY_BLOCK;

	/* Its box, with the images its style names. */
	part = box_new(tree, LAYOUT_BLOCK, &element->node, own, LAYOUT_WRITABLE_NO);
	free(own);
	if (part == NULL)
		return ENOMEM;
	part->pseudo = pseudo;
	part->parent = box;
	*out = part;

	/* Succeeded: the control's box has the part. */
	return 0;
}

/*
 * Tells whether a UTF-16 unit is punctuation that belongs to a first letter: 1 for one that can stand on either side of
 * the letter, 2 for a dash or an opening bracket, which only comes before it, 0 for any other unit.
 */
static int
box_letter_punctuation(
	uint16_t unit)
{
	/* The first and the last unit of each run of punctuation, by Unicode's general categories (the runs of common scripts). */
	static const uint16_t runs[][2] = {
		{ 0x21, 0x23 }, { 0x25, 0x2a }, { 0x2c, 0x2f }, { 0x3a, 0x3b }, { 0x3f, 0x40 }, { 0x5b, 0x5d }, { 0x5f, 0x5f },
		{ 0x7b, 0x7b }, { 0x7d, 0x7d }, { 0xa1, 0xa1 }, { 0xa7, 0xa7 }, { 0xab, 0xab }, { 0xb6, 0xb7 }, { 0xbb, 0xbb },
		{ 0xbf, 0xbf }, { 0x60c, 0x60d }, { 0x61b, 0x61b }, { 0x61d, 0x61f }, { 0x2010, 0x2027 }, { 0x2030, 0x2043 },
		{ 0x2045, 0x2051 }, { 0x2053, 0x205e }, { 0x2308, 0x230b }, { 0x2768, 0x2775 }, { 0x27e6, 0x27ef }, { 0x3001, 0x3003 },
		{ 0x3008, 0x3011 }, { 0x3014, 0x301f }, { 0x3030, 0x3030 }, { 0x303d, 0x303d }, { 0x30a0, 0x30a0 }, { 0x30fb, 0x30fb },
		{ 0xff01, 0xff03 }, { 0xff05, 0xff0a }, { 0xff0c, 0xff0f }, { 0xff1a, 0xff1b }, { 0xff1f, 0xff20 }, { 0xff3b, 0xff3d },
		{ 0xff3f, 0xff3f }, { 0xff5b, 0xff5b }, { 0xff5d, 0xff5d }, { 0xff5f, 0xff65 }
	};
	/* The dashes and the opening brackets among them. */
	static const uint16_t before[] = {
		0x28, 0x2d, 0x5b, 0x7b, 0x2010, 0x2011, 0x2012, 0x2013, 0x2014, 0x2015, 0x201a, 0x201e, 0x2045, 0x2308, 0x230a, 0x2768,
		0x276a, 0x276c, 0x276e, 0x2770, 0x2772, 0x2774, 0x27e6, 0x27e8, 0x27ea, 0x27ec, 0x27ee, 0x3008, 0x300a, 0x300c, 0x300e,
		0x3010, 0x3014, 0x3016, 0x3018, 0x301a, 0x301c, 0x301d, 0x3030, 0x30a0, 0xff08, 0xff0d, 0xff3b, 0xff5b, 0xff5f, 0xff62
	};
	size_t index;

	/* One that only comes before the letter. */
	for (index = 0; index < sizeof(before) / sizeof(before[0]); index++) {
		if (before[index] == unit)
			return 2;
	}

	/* Any other punctuation. */
	for (index = 0; index < sizeof(runs) / sizeof(runs[0]); index++) {
		if (unit >= runs[index][0] && unit <= runs[index][1])
			return 1;
	}

	/* Not punctuation. */
	return 0;
}

/* Tells whether a text has a bidirectional formatting character (U+202A to U+202E, U+2066 to U+2069). */
static int
box_holds_bidi_controls(
	const uint16_t *text,
	size_t length)
{
	size_t index;

	for (index = 0; index < length; index++) {
		if ((uint16_t)(text[index] - 0x202aU) <= 4U || (uint16_t)(text[index] - 0x2066U) <= 3U)
			return 1;
	}
	return 0;
}

/* Splits at their bidirectional formatting characters the texts made in this build below a box. */
static int
box_split_bidi(
	struct layout_tree *tree,
	struct layout_box *box,
	int depth)
{
	struct layout_box *child;
	struct layout_box *next;
	int error;

	if (depth >= LAYOUT_DEPTH_MAX)
		return 0;
	for (child = box->first_child; child != NULL; child = next) {
		/* The boxes a split adds come before the next one, and are not looked at again. */
		next = child->next;

		/* A box of the previous tree was split as it was made. */
		if (child->born != tree->serial)
			continue;
		if (child->kind == LAYOUT_TEXT)
			error = box_split_bidi_text(tree, box, child);
		else
			error = box_split_bidi(tree, child, depth + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the texts below are split. */
	return 0;
}

/*
 * Puts the text between each pair of bidirectional formatting characters of a text box (in parent) into an anonymous
 * inline box whose direction and unicode-bidi do what the pair does (UAX #9 rules X1 to X8): LRE, RLE, LRO, RLO with
 * PDF, and LRI, RLI, FSI with PDI.  A pair not closed runs to the end of the text, and a closing one with no opening
 * does nothing.  The characters stay in the text, outside the boxes, and draw nothing.
 */
static int
box_split_bidi_text(
	struct layout_tree *tree,
	struct layout_box *parent,
	struct layout_box *text)
{
	struct layout_box *open[BOX_BIDI_DEPTH];
	unsigned char isolate[BOX_BIDI_DEPTH];
	struct layout_box *current;
	struct layout_box *last;
	struct layout_box *part;
	struct layout_box *made;
	struct css_style style;
	const uint16_t *units;
	const size_t *map;
	size_t length;
	size_t source;
	size_t start;
	size_t end;
	size_t index;
	size_t overflow;
	uint32_t unit;
	int depth;
	int opening;
	int isolating;
	int closing;
	int keep;
	int found;
	int i;

	units = text->text;
	length = text->text_length;
	if (units == NULL || text->first_letter || text->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
	    !box_holds_bidi_controls(units, length))
		return 0;
	map = text->text_map;
	source = text->text_source;

	/* The text box keeps the text up to the first split; the rest goes in text boxes after it, in the boxes of the pairs. */
	current = parent;
	last = text;
	depth = 0;
	overflow = 0;
	start = 0;
	made = NULL;
	for (index = 0; index <= length; index++) {
		/* What the unit does: opens a pair, closes some, or neither. */
		unit = index < length ? units[index] : 0U;
		opening = (unit >= 0x202aU && unit <= 0x202bU) || (unit >= 0x202dU && unit <= 0x202eU) || (unit >= 0x2066U && unit <= 0x2068U);
		isolating = unit >= 0x2066U && unit <= 0x2068U;
		closing = 0;
		keep = depth;
		if (opening && (depth == BOX_BIDI_DEPTH || index + 1U >= length)) {
			overflow++;
			opening = 0;
		} else if (unit == 0x202cU || unit == 0x2069U) {
			if (overflow != 0) {
				overflow--;
			} else if (unit == 0x202cU) {
				if (depth > 0 && !isolate[depth - 1]) {
					keep = depth - 1;
					closing = 1;
				}
			} else {
				for (i = depth - 1; i >= 0 && !isolate[i]; i--)
					continue;
				if (i >= 0) {
					keep = i;
					closing = 1;
				}
			}
		}
		if (!opening && !closing && index < length)
			continue;

		/* The text so far goes where it is: with an opening character, before the pair's box; without a closing one, inside. */
		end = opening ? index + 1U : index;
		if (end > start) {
			if (made == NULL && start == 0 && current == parent) {
				text->text_length = end;
				made = text;
			} else {
				part = box_new(tree, LAYOUT_TEXT, text->node, text->style, LAYOUT_WRITABLE_NO);
				if (part == NULL)
					return ENOMEM;
				part->pseudo = text->pseudo;
				part->text = units + start;
				part->text_length = end - start;
				part->text_source = map != NULL ? map[start] : source + start;
				if (map != NULL)
					part->text_map = map + start;
				if (current == parent) {
					part->parent = parent;
					part->next = last->next;
					last->next = part;
					if (parent->last_child == last)
						parent->last_child = part;
					last = part;
				} else {
					box_append(current, part);
				}
				made = part;
			}
		}
		start = end;
		if (closing) {
			depth = keep;
			current = depth > 0 ? open[depth - 1] : parent;
		}
		if (!opening)
			continue;

		/* The pair's box: the direction its character names, or for FSI that of the first strong character it holds. */
		box_anonymous_style(text->style, &style);
		style.display = CSS_DISPLAY_INLINE;
		style.zoom_eff = text->style->zoom_eff;
		found = unit == 0x202bU || unit == 0x202eU || unit == 0x2067U;
		if (unit == 0x2068U)
			found = box_bidi_first_strong(units + index + 1U, length - index - 1U) == WB_BIDI_RIGHT;
		style.direction = found ? CSS_DIRECTION_RTL : CSS_DIRECTION_LTR;
		style.unicode_bidi = CSS_UNICODE_BIDI_EMBED;
		if (isolating)
			style.unicode_bidi = CSS_UNICODE_BIDI_ISOLATE;
		else if (unit == 0x202dU || unit == 0x202eU)
			style.unicode_bidi = CSS_UNICODE_BIDI_BIDI_OVERRIDE;
		part = box_new(tree, LAYOUT_INLINE, NULL, &style, box_writable(&style, NULL, current, 0, 0, CSS_FLOAT_NONE, 0));
		if (part == NULL)
			return ENOMEM;
		part->bidi_control = 1;
		if (current == parent) {
			part->parent = parent;
			part->next = last->next;
			last->next = part;
			if (parent->last_child == last)
				parent->last_child = part;
			last = part;
		} else {
			box_append(current, part);
		}
		open[depth] = part;
		isolate[depth] = (unsigned char)isolating;
		depth++;
		current = part;
	}

	/* Succeeded: each pair's text is in its box. */
	return 0;
}

/* The first strong direction of the text after an FSI up to its PDI, past what inner isolates hold (WB_BIDI_LEFT when none). */
static int
box_bidi_first_strong(
	const uint16_t *text,
	size_t length)
{
	uint32_t code_point;
	size_t offset;
	size_t used;
	size_t inner;
	int class;

	inner = 0;
	for (offset = 0; offset < length; offset += used) {
		used = wb_utf16_decode(text + offset, length - offset, &code_point);
		if (code_point >= 0x2066U && code_point <= 0x2068U) {
			inner++;
		} else if (code_point == 0x2069U) {
			if (inner == 0)
				break;
			inner--;
		} else if (inner == 0) {
			class = wb_bidi_class(code_point);
			if (class == WB_BIDI_LEFT || class == WB_BIDI_RIGHT)
				return class;
		}
	}
	return WB_BIDI_LEFT;
}

/*
 * Moves the first units of a text box (child, in parent; end of them) into a box of the element's ::first-letter before
 * it.  The box inherits from the one the text is in, as the letter would without it.  The boxes between the element's
 * and the text are not taken for a later tree, as their text is cut for this one; one taken from the previous tree for
 * this one is laid out again.
 */
static int
box_first_letter_part(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *parent,
	struct layout_box *child,
	size_t end)
{
	struct layout_box *part;
	struct layout_box *letter;
	struct layout_box *last;
	struct layout_box *up;
	struct layout_box **link;
	int error;

	/* The pseudo-element's box, which is made as the parent's last child. */
	last = parent->last_child;
	error = box_gauge_part(tree, css, element, parent, CSS_PSEUDO_ELEMENT_FIRST_LETTER, &part);
	if (error != 0)
		return error;

	/* Goes before the text instead. */
	last->next = NULL;
	parent->last_child = last;
	link = &parent->first_child;
	while (*link != child)
		link = &(*link)->next;
	part->next = child;
	*link = part;

	/* The letter's text box in it. */
	letter = box_new(tree, LAYOUT_TEXT, child->node, part->style, LAYOUT_WRITABLE_NO);
	if (letter == NULL)
		return ENOMEM;
	letter->first_letter = 1;
	letter->text = child->text;
	letter->text_length = end;
	letter->text_source = child->text_source;
	box_append(part, letter);
	part->children_inline = 1;

	/* The rest keeps the text box it was. */
	child->text += end;
	child->text_length -= end;
	child->text_source += end;

	/* The boxes up to the element's hold a text cut for it: what was kept of their layout goes, and they are built again next time. */
	for (up = child; up != NULL && up->node != &element->node; up = up->parent) {
		up->ordered = 1;
		up->reuse_recorded = 0;
		layout_forget_widths(up);
		layout_memo_clear(up);
	}

	/* A box taken from the previous tree has the fonts of the letter picked. */
	if (parent->born != tree->serial)
		tree->marker_taken = 1;

	/* Succeeded: the letter has the pseudo-element's box. */
	return 0;
}

/* Finds the first text of a block container's first line and splits its first letter off. */
static int
box_first_letter_in(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *parent,
	int depth,
	int *done)
{
	struct layout_box *child;
	size_t start;
	size_t end;
	size_t length;
	int error;

	if (depth > 16)
		return 0;
	for (child = parent->first_child; child != NULL && !*done; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;
		if (child->kind == LAYOUT_INLINE || child->kind == LAYOUT_BLOCK) {
			/* Something that is not text before any text stops the search: a replaced or atomic box has no first letter. */
			if (child->replaced || child->atomic) {
				*done = 1;
				return 0;
			}
			if (child->style->display == CSS_DISPLAY_FLEX || child->style->display == CSS_DISPLAY_GRID ||
			    child->style->display == CSS_DISPLAY_INLINE_FLEX || child->style->display == CSS_DISPLAY_INLINE_GRID ||
			    child->style->display == CSS_DISPLAY_TABLE || child->style->display == CSS_DISPLAY_INLINE_TABLE) {
				*done = 1;
				return 0;
			}
			error = box_first_letter_in(tree, css, element, child, depth + 1, done);
			if (error != 0)
				return error;
			continue;
		}
		if (child->kind != LAYOUT_TEXT) {
			*done = 1;
			return 0;
		}

		/* The first typographic unit: after the collapsible space, the punctuation, a letter and the punctuation after it. */
		length = child->text_length;
		start = 0;
		while (start < length && (child->text[start] == ' ' || child->text[start] == '\t' || child->text[start] == '\n' ||
		    child->text[start] == '\r' || child->text[start] == '\f'))
			start++;
		if (start >= length)
			continue;
		*done = 1;
		end = start;
		while (end < length && (child->text[end] == ' ' || box_letter_punctuation(child->text[end]) != 0))
			end++;

		/* Punctuation alone, or before an ideographic space, is no first letter. */
		if (end >= length || (end > start && child->text[end] == 0x3000))
			return 0;

		/* The letter is its whole cluster, so that a flag, an emoji sequence or a letter's marks are not cut. */
		end = text_cluster_end(child->text, length, end);
		while (end < length && box_letter_punctuation(child->text[end]) == 1)
			end++;

		/* The letter gets its box before the rest. */
		error = box_first_letter_part(tree, css, element, parent, child, end);
		return error;
	}
	return 0;
}

/*
 * Computes the style of a details element's ::details-content pseudo-element into *out (malloc'd), from the element's
 * own style (given); NULL for an element that is not a details or a ::details-content that makes no box of its own
 * (display: contents).  A ::details-content is a block unless the rules say otherwise.
 */
static int
box_details_style(
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *given,
	struct css_style **out)
{
	struct css_style *style;
	int error;

	/* Only a details element some rule (the user agent's sheet's, for any) gives a ::details-content. */
	*out = NULL;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_DETAILS)
		return 0;
	if ((given->pseudo_elements & (1 << CSS_PSEUDO_ELEMENT_DETAILS_CONTENT)) == 0)
		return 0;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = css_engine_compute_pseudo(css, element, CSS_PSEUDO_ELEMENT_DETAILS_CONTENT, given, style);
	if (error != 0) {
		free(style);
		return error;
	}
	if (style->display == CSS_DISPLAY_INLINE)
		style->display = CSS_DISPLAY_BLOCK;
	if (style->display == CSS_DISPLAY_CONTENTS) {
		free(style);
		return 0;
	}
	*out = style;
	return 0;
}

/*
 * Gives a details element that has no summary child the summary it shows in its place: a list item of the text
 * "Details" with the disclosure marker of the element's state, after the ::before box.  *out is that box, NULL for an
 * element that is not a details or has a summary.
 */
static int
box_details_summary(
	struct layout_tree *tree,
	struct dom_element *element,
	struct layout_box *box,
	struct layout_box **out)
{
	static const char label[] = "Details";
	struct css_style style;
	struct layout_box *summary;
	struct layout_box *text_box;
	struct dom_node *child;
	uint16_t *units;
	size_t index;
	int error;

	/* Only an HTML details without an HTML summary child. */
	*out = NULL;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_DETAILS)
		return 0;
	for (child = element->node.first_child; child != NULL; child = child->next) {
		if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_SUMMARY))
			return 0;
	}

	/* A list item of the details' inherited properties, its marker the one of a summary of an open or closed details. */
	box_anonymous_style(box->style, &style);
	style.display = CSS_DISPLAY_LIST_ITEM;
	style.list_style = dom_attribute_ascii(element, "open") != NULL ? CSS_LIST_DISCLOSURE_OPEN : CSS_LIST_DISCLOSURE_CLOSED;
	style.list_style_inside = 1;
	summary = box_new(tree, LAYOUT_BLOCK, NULL, &style, box_writable(&style, NULL, box, 0, 0, CSS_FLOAT_NONE, 0));
	if (summary == NULL)
		return ENOMEM;

	/* Its text, in the tree's arena. */
	units = wb_arena_alloc(&tree->arena, (sizeof(label) - 1) * sizeof(uint16_t));
	if (units == NULL)
		return ENOMEM;
	for (index = 0; index < sizeof(label) - 1; index++)
		units[index] = (uint16_t)label[index];
	text_box = box_new(tree, LAYOUT_TEXT, NULL, &style, LAYOUT_WRITABLE_NO);
	if (text_box == NULL)
		return ENOMEM;
	text_box->text = units;
	text_box->text_length = sizeof(label) - 1;
	box_append(summary, text_box);
	error = box_fix_children(tree, summary);
	if (error != 0)
		return error;
	error = box_marker(tree, summary, 0);
	if (error != 0)
		return error;
	summary->made_summary = 1;

	/* It goes first, after the ::before box. */
	summary->parent = box;
	if (box->first_child != NULL && box->first_child->pseudo == CSS_PSEUDO_ELEMENT_BEFORE) {
		summary->next = box->first_child->next;
		box->first_child->next = summary;
	} else {
		summary->next = box->first_child;
		box->first_child = summary;
	}
	if (summary->next == NULL)
		box->last_child = summary;
	*out = summary;
	return 0;
}

/*
 * Gives an HTML optgroup element outside a select its label row before its
 * children (after ::before): an anonymous block carrying the label attribute's
 * text, with the option-row padding and minimum block size even when empty.
 */
static int
box_optgroup_label(
	struct layout_tree *tree,
	struct dom_element *element,
	struct layout_box *box)
{
	struct css_style style;
	struct wb_units text;
	struct layout_box *label;
	struct layout_box *text_box;
	uint16_t *units;
	int error;

	/* Only an HTML optgroup that generates a box of its own. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_OPTGROUP)
		return 0;

	/* Reads the label attribute into a temporary UTF-16 buffer. */
	wb_units_init(&text);
	error = dom_optgroup_label(element, &text);
	if (error != 0) {
		wb_units_release(&text);
		return error;
	}

	/* Builds an anonymous block inheriting the optgroup's font and color. */
	box_anonymous_style(box->style, &style);
	style.zoom_eff = box->style->zoom_eff;
	style.display = CSS_DISPLAY_BLOCK;
	style.white_space = CSS_WHITE_SPACE_NOWRAP;
	style.min_height.unit = CSS_UNIT_PX;
	style.min_height.value = 1.2f * box->style->font_size;
	style.padding[CSS_LEFT].unit = CSS_UNIT_PX;
	style.padding[CSS_LEFT].value = 2.0f * box->style->zoom_eff;
	style.padding[CSS_RIGHT].unit = CSS_UNIT_PX;
	style.padding[CSS_RIGHT].value = 2.0f * box->style->zoom_eff;
	style.padding[CSS_BOTTOM].unit = CSS_UNIT_PX;
	style.padding[CSS_BOTTOM].value = 1.0f * box->style->zoom_eff;
	label = box_new(tree, LAYOUT_BLOCK, NULL, &style, box_writable(&style, NULL, box, 0, 0, CSS_FLOAT_NONE, 0));
	if (label == NULL) {
		wb_units_release(&text);
		return ENOMEM;
	}

	/* Places the label's text inside the anonymous block when non-empty. */
	if (text.length > 0U) {
		units = wb_arena_alloc(&tree->arena, text.length * sizeof(uint16_t));
		if (units == NULL) {
			wb_units_release(&text);
			return ENOMEM;
		}
		memcpy(units, text.data, text.length * sizeof(uint16_t));
		text_box = box_new(tree, LAYOUT_TEXT, NULL, &style, LAYOUT_WRITABLE_NO);
		if (text_box == NULL) {
			wb_units_release(&text);
			return ENOMEM;
		}
		text_box->text = units;
		text_box->text_length = text.length;
		box_append(label, text_box);
		error = box_fix_children(tree, label);
		if (error != 0) {
			wb_units_release(&text);
			return error;
		}
	}
	wb_units_release(&text);

	/* Inserts the label row first, after any ::before pseudo-element box. */
	label->parent = box;
	if (box->first_child != NULL && box->first_child->pseudo == CSS_PSEUDO_ELEMENT_BEFORE) {
		label->next = box->first_child->next;
		box->first_child->next = label;
	} else {
		label->next = box->first_child;
		box->first_child = label;
	}
	if (label->next == NULL)
		box->last_child = label;

	/* Succeeded: the optgroup's label row is in place. */
	return 0;
}

/*
 * Wraps a details element's content (every child box but its first summary's, or the summary box_details_summary
 * made, and the ::before box) in the box of its ::details-content pseudo-element, of the style box_details_style
 * computed (none for NULL or display: none).
 */
static int
box_details_content(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *style,
	const struct layout_box *made)
{
	struct layout_box *wrapper;
	struct layout_box *child;
	struct layout_box *next;
	const struct dom_element *summary;
	int seen_summary;
	int error;

	if (style == NULL || style->display == CSS_DISPLAY_NONE)
		return 0;
	wrapper = box_new(tree, LAYOUT_BLOCK, NULL, style, box_writable(style, NULL, box, 0, 0, CSS_FLOAT_NONE, 0));
	if (wrapper == NULL)
		return ENOMEM;

	/* Every box but the ::before box and the first summary's moves into it, the text before that summary too, and the ::before of a child of display: contents. */
	seen_summary = 0;
	child = box->first_child;
	box->first_child = NULL;
	box->last_child = NULL;
	while (child != NULL) {
		next = child->next;
		child->next = NULL;
		summary = child->node != NULL && child->node->type == DOM_ELEMENT ? (const struct dom_element *)child->node : NULL;
		if (!seen_summary && ((child->node == NULL && child->contents_of == NULL) || (summary != NULL && summary->ns == DOM_NS_HTML && summary->tag == DOM_TAG_SUMMARY))) {
			if (summary != NULL || child == made)
				seen_summary = 1;
			box_append(box, child);
		} else {
			box_append(wrapper, child);
		}
		child = next;
	}
	if (tree->unskip && style->content_visibility == 2)
		wrapper->unskipped = 1;
	box_append(box, wrapper);
	wrapper->children_inline = 0;
	error = box_fix_children(tree, wrapper);
	return error;
}

/* The most counters in scope at once; the ones past it are not made. */
#define BOX_COUNTERS_MAX 1024

/* The key two names of a counter are compared by: list-item is the one counter the list items make, and has no name of its own. */
static const struct vm_string *
box_counter_key(
	const struct vm_string *name)
{
	if (vm_string_equal_ascii(name, "list-item"))
		return NULL;
	return name;
}

/* Tells whether a counter in the stack has a name (as box_counter_key gives it). */
static int
box_counter_named(
	const struct layout_counter *counter,
	const struct vm_string *key)
{
	if (counter->name == NULL || key == NULL)
		return counter->name == key;
	return counter->name == key || vm_string_equal(counter->name, key);
}

/* Finds the innermost counter of a name; NULL for none. */
static struct layout_counter *
box_counter_innermost(
	struct layout_tree *tree,
	const struct vm_string *key)
{
	size_t index;

	for (index = tree->counter_count; index > 0; index--) {
		if (box_counter_named(&tree->counters[index - 1U], key))
			return &tree->counters[index - 1U];
	}
	return NULL;
}

/* Finds the innermost counter of a name inside the current style containment scope; NULL for none. */
static struct layout_counter *
box_counter_scoped(
	struct layout_tree *tree,
	const struct vm_string *key)
{
	size_t index;

	for (index = tree->counter_count; index > tree->counter_floor; index--) {
		if (box_counter_named(&tree->counters[index - 1U], key))
			return &tree->counters[index - 1U];
	}
	return NULL;
}

/* The most names of counters a box keeps as read; one whose content reads more is built again. */
#define BOX_COUNTER_READS_MAX 8

/* Notes that the content of the element being built reads the counters of a name (once for each name). */
static void
box_counter_read_note(
	struct layout_tree *tree,
	const struct vm_string *key)
{
	const struct vm_string **grown;
	size_t capacity;
	size_t index;

	/* A name the element's content read already. */
	for (index = tree->read_mark; index < tree->read_count; index++) {
		if (tree->read_names[index] == key)
			return;
	}

	/* No more are kept: the element's box, and so what holds it, is built again. */
	if (tree->read_count - tree->read_mark >= BOX_COUNTER_READS_MAX) {
		tree->ordered_content = 1;
		return;
	}

	/* Makes room for the name; without memory the box is built again too. */
	if (tree->read_count == tree->read_capacity) {
		capacity = tree->read_capacity == 0 ? 16U : tree->read_capacity * 2U;
		grown = realloc(tree->read_names, capacity * sizeof(*grown));
		if (grown == NULL) {
			tree->ordered_content = 1;
			return;
		}
		tree->read_names = grown;
		tree->read_capacity = capacity;
	}
	tree->read_names[tree->read_count] = key;
	tree->read_count++;
}

/*
 * Hashes the values of the counters of a name in scope, the outermost first, with their number (no counter and a counter of
 * 0 differ: a counter an element before made is seen only where none of the name is outside it).
 */
static uint32_t
box_counter_values(
	const struct layout_tree *tree,
	const struct vm_string *key)
{
	uint32_t hash;
	uint32_t found;
	size_t index;
	int named;

	/* FNV-1a over the values, then over how many there are. */
	hash = 2166136261U;
	found = 0;
	for (index = 0; index < tree->counter_count; index++) {
		named = box_counter_named(&tree->counters[index], key);
		if (!named)
			continue;
		hash = (hash ^ (uint32_t)tree->counters[index].value) * 16777619U;
		found++;
	}
	hash = (hash ^ found) * 16777619U;

	/* The hash of the values read. */
	return hash;
}

/*
 * Keeps with a box the counters its element's content read, with their values as they are now that the element is built:
 * only the counters in scope after it are in the stack (box_counters_leave).  Without memory the box is built again.
 */
static void
box_counter_reads_keep(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_counter_read *read;
	size_t index;

	/* One record for each name. */
	for (index = tree->read_mark; index < tree->read_count; index++) {
		read = wb_arena_alloc(&tree->arena, sizeof(*read));
		if (read == NULL) {
			box->counter_reads = NULL;
			box->ordered = 1;
			tree->ordered_content = 1;
			return;
		}
		read->name = tree->read_names[index];
		read->values = box_counter_values(tree, read->name);
		read->next = box->counter_reads;
		box->counter_reads = read;
	}
}

/* Gives the names an element's content read to what holds the element, whose own begin at saved_mark. */
static void
box_counter_reads_give(
	struct layout_tree *tree,
	size_t saved_mark)
{
	size_t first;
	size_t end;
	size_t index;

	/* Notes each again for the holder; a note never writes past the one it reads. */
	first = tree->read_mark;
	end = tree->read_count;
	tree->read_count = first;
	tree->read_mark = saved_mark;
	for (index = first; index < end; index++)
		box_counter_read_note(tree, tree->read_names[index]);
}

/* Frees the names of the counters read, which are kept only while the boxes are built. */
static void
box_counter_reads_close(
	struct layout_tree *tree)
{
	free(tree->read_names);
	tree->read_names = NULL;
	tree->read_count = 0;
	tree->read_capacity = 0;
	tree->read_mark = 0;
}

/* Makes a counter in the stack (none when the room runs out); returns it, or NULL. */
static struct layout_counter *
box_counter_push(
	struct layout_tree *tree,
	const struct vm_string *key,
	int value,
	int depth)
{
	struct layout_counter *grown;
	size_t capacity;

	if (tree->counter_count >= BOX_COUNTERS_MAX)
		return NULL;
	if (tree->counter_count == tree->counter_capacity) {
		capacity = tree->counter_capacity == 0 ? 16U : tree->counter_capacity * 2U;
		grown = realloc(tree->counters, capacity * sizeof(*grown));
		if (grown == NULL)
			return NULL;
		tree->counters = grown;
		tree->counter_capacity = capacity;
	}
	tree->counters[tree->counter_count].name = key;
	tree->counters[tree->counter_count].value = value;
	tree->counters[tree->counter_count].depth = depth;
	tree->counters[tree->counter_count].reversed = 0;
	tree->counters[tree->counter_count].list = 0;
	tree->counter_count++;
	return &tree->counters[tree->counter_count - 1U];
}

/* Resets a counter (counting up): a counter of the same name an earlier sibling made is replaced, else a new one is nested; returns it, or NULL. */
static struct layout_counter *
box_counter_reset(
	struct layout_tree *tree,
	const struct vm_string *key,
	int value,
	int depth)
{
	struct layout_counter *counter;

	counter = box_counter_innermost(tree, key);
	if (counter != NULL && counter->depth == depth) {
		counter->value = value;
		counter->reversed = 0;
		counter->list = 0;
		return counter;
	}
	return box_counter_push(tree, key, value, depth);
}

/* Adds to a counter (making it at this depth when none is in scope), staying in the range of an int. */
static void
box_counter_add(
	struct layout_tree *tree,
	const struct vm_string *key,
	int amount,
	int depth)
{
	struct layout_counter *counter;
	int64_t sum;

	counter = box_counter_scoped(tree, key);
	if (counter == NULL)
		counter = box_counter_push(tree, key, 0, depth);
	if (counter == NULL)
		return;
	sum = (int64_t)counter->value + amount;
	if (sum > 2147483647)
		sum = 2147483647;
	if (sum < -2147483647)
		sum = -2147483647;
	counter->value = (int)sum;
}

/* Sets a counter (making it at this depth when none is in scope). */
static void
box_counter_set(
	struct layout_tree *tree,
	const struct vm_string *key,
	int value,
	int depth)
{
	struct layout_counter *counter;

	counter = box_counter_scoped(tree, key);
	if (counter == NULL)
		counter = box_counter_push(tree, key, 0, depth);
	if (counter != NULL)
		counter->value = value;
}

/* Tells whether a counter list has an operation on a counter of a name. */
static int
box_counter_listed(
	const struct css_counter_list *list,
	const struct vm_string *key)
{
	size_t index;

	if (list == NULL)
		return 0;
	for (index = 0; index < list->count; index++) {
		if (box_counter_key(list->ops[index].name) == key)
			return 1;
	}
	return 0;
}

/* Reads an element's attribute as an integer (white space before it and a sign allowed; 1 when it holds one). */
static int
box_attribute_integer(
	const struct dom_element *element,
	const char *name,
	int *value)
{
	const struct vm_string *text;
	size_t index;
	size_t at;
	uint16_t unit;
	int64_t number;
	int negative;
	int digits;

	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].ns == DOM_NS_NONE && vm_string_equal_ascii(element->attributes[index].name, name))
			break;
	}
	if (index == element->attribute_count)
		return 0;
	text = element->attributes[index].value;
	at = 0;
	while (at < text->length) {
		unit = vm_string_at(text, at);
		if (unit != 0x20U && unit != 0x09U && unit != 0x0aU && unit != 0x0cU && unit != 0x0dU)
			break;
		at++;
	}
	negative = 0;
	if (at < text->length && (vm_string_at(text, at) == '-' || vm_string_at(text, at) == '+')) {
		negative = vm_string_at(text, at) == '-';
		at++;
	}
	number = 0;
	digits = 0;
	while (at < text->length) {
		unit = vm_string_at(text, at);
		if (unit < '0' || unit > '9')
			break;
		if (number < 2147483647)
			number = number * 10 + (unit - '0');
		digits++;
		at++;
	}
	if (digits == 0)
		return 0;
	if (number > 2147483647)
		number = 2147483647;
	*value = (int)(negative ? -number : number);
	return 1;
}

/* Tells whether a node is an HTML ol, ul or menu (a list that counts its items). */
static int
box_list_element(
	const struct dom_node *node)
{
	const struct dom_element *element;

	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	return element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_OL || element->tag == DOM_TAG_UL || element->tag == DOM_TAG_MENU);
}

/*
 * Counts a list's items for a reversed count: its li children that are not hidden.  HTML counts the li elements the list owns,
 * those under another element in it (as <ol reversed><div><li>) too; only the children are counted here.
 */
static int
box_list_items(
	const struct dom_element *list)
{
	const struct dom_node *child;
	int count;

	count = 0;
	for (child = list->node.first_child; child != NULL; child = child->next) {
		if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_LI) && dom_attribute_ascii((const struct dom_element *)child, "hidden") == NULL && count < 2147483646)
			count++;
	}
	return count;
}

/*
 * Sets the counters of an element (or of a pseudo-element, whose element is NULL) in the order the document builds them: the
 * lists an ol, ul or menu starts, counter-reset, counter-increment, the list item's own count, then counter-set.  The counters
 * made stay until the element's parent is left (box_counters_leave).
 */
static void
box_counters_apply(
	struct layout_tree *tree,
	const struct dom_element *element,
	const struct css_style *style,
	int depth)
{
	const struct css_counter_list *list;
	struct layout_counter *counter;
	size_t index;
	size_t first;
	size_t kept;
	size_t outer;
	int reversed;
	int counts;
	int numbered;
	int sets_counter;
	int start;

	/*
	 * A counter an earlier sibling made is inherited only when the parent has none of the name: the siblings' counters
	 * (the entries of this depth at the top of the stack) of a name the outer ones have are dropped.
	 */
	first = tree->counter_count;
	while (first > tree->counter_floor && tree->counters[first - 1U].depth == depth)
		first--;
	kept = first;
	for (index = first; index < tree->counter_count; index++) {
		for (outer = tree->counter_floor; outer < first; outer++) {
			if (box_counter_named(&tree->counters[outer], tree->counters[index].name))
				break;
		}
		if (outer == first)
			tree->counters[kept++] = tree->counters[index];
	}
	tree->counter_count = kept;

	/*
	 * A pseudo-element's counters are set while its element's boxes are built, so that box is not taken (an element's own
	 * are set again when its box is taken, and count only for what holds it).
	 */
	sets_counter = box_style_counts(style);
	if (element == NULL && sets_counter != 0)
		tree->ordered_content = 1;

	/* An ordered or unordered list starts the count of its items: an ol from its start attribute, a reversed one down from it (or from the number of its items). */
	if (element != NULL && box_list_element(&element->node) && !box_counter_listed(style->counter_reset, NULL)) {
		reversed = element->tag == DOM_TAG_OL && dom_attribute_ascii(element, "reversed") != NULL;
		if (element->tag != DOM_TAG_OL || !box_attribute_integer(element, "start", &start))
			start = reversed ? box_list_items(element) : 1;
		counter = box_counter_reset(tree, NULL, reversed ? (start < 2147483647 ? start + 1 : start) : start - 1, depth);
		if (counter != NULL) {
			counter->reversed = reversed;
			counter->list = 1;
		}
	}

	list = style->counter_reset;
	for (index = 0; list != NULL && index < list->count; index++)
		box_counter_reset(tree, box_counter_key(list->ops[index].name), list->ops[index].value, depth);
	list = style->counter_increment;
	for (index = 0; list != NULL && index < list->count; index++)
		box_counter_add(tree, box_counter_key(list->ops[index].name), list->ops[index].value, depth);

	/*
	 * A list item counts itself (down in a reversed list) unless counter-increment says what list-item does; a summary does
	 * not.  An li with a value attribute takes it as its number (HTML's hint of counter-set: list-item, in whatever list holds
	 * it), unless the author's counter-set takes the hint's place.
	 *
	 * The boxes taken from the tree do not pass through here, so a box is not taken when an item in it changes a count its
	 * parent list did not start: that changes what follows its parent.  Nor when an item starts a count itself, whatever its
	 * marker shows, or a numbered item counts with one an earlier sibling item started: a list or item put before it later,
	 * or its parent become an item, would carry a count on to it, and on from it to what follows.  A count an earlier
	 * sibling list started is given back from the list's box when the list is taken.
	 */
	if (css_style_list_item(style)) {
		counter = box_counter_scoped(tree, NULL);
		counts = !box_counter_listed(style->counter_increment, NULL) && (element == NULL || !dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SUMMARY));
		numbered = element != NULL && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_LI) && style->counter_set == NULL &&
		    box_attribute_integer(element, "value", &start);
		if ((counts || numbered) && counter != NULL && counter->depth < depth &&
		    (counter->depth != depth - 1 || element == NULL || !box_list_element(element->node.parent)))
			tree->ordered_content = 1;
		if ((counts || numbered) && counter == NULL)
			tree->ordered_content = 1;
		if ((counts || numbered) && (style->list_style == CSS_LIST_DECIMAL || style->list_style == CSS_LIST_NAMED || style->list_style >= CSS_LIST_NUMBERED) && counter != NULL && counter->depth == depth && !counter->list)
			tree->ordered_content = 1;
		if (counts)
			box_counter_add(tree, NULL, counter != NULL && counter->reversed ? -1 : 1, depth);
		if (numbered)
			box_counter_set(tree, NULL, start, depth);
	}
	list = style->counter_set;
	for (index = 0; list != NULL && index < list->count; index++)
		box_counter_set(tree, box_counter_key(list->ops[index].name), list->ops[index].value, depth);

	/* A list item's number is its count as it is now. */
	if (element != NULL && css_style_list_item(style)) {
		counter = box_counter_innermost(tree, NULL);
		tree->list_value = counter != NULL ? counter->value : 0;
	}
}

/* Tells whether a style resets, steps or sets a counter. */
static int
box_style_counts(
	const struct css_style *style)
{
	/* A counter the style starts. */
	if (style->counter_reset != NULL)
		return 1;

	/* A counter it steps. */
	if (style->counter_increment != NULL)
		return 1;

	/* A counter it sets. */
	if (style->counter_set != NULL)
		return 1;

	/* None. */
	return 0;
}

/* Ends the scope of the counters the elements below the one at a depth made. */
static void
box_counters_leave(
	struct layout_tree *tree,
	int depth)
{
	while (tree->counter_count > 0 && tree->counters[tree->counter_count - 1U].depth > depth)
		tree->counter_count--;
}

/*
 * Keeps with the box of an ol, ul or menu the count its items left (after box_counters_leave): the count stays in scope for
 * the list's later siblings, and a box taken from the tree does not pass through the items.  A list that started no count
 * (the stack was full) is not taken from the tree.
 */
static void
box_list_end_take(
	struct layout_tree *tree,
	const struct dom_element *element,
	struct layout_box *box,
	int depth)
{
	const struct layout_counter *counter;

	if (!box_list_element(&element->node))
		return;
	counter = box_counter_innermost(tree, NULL);
	if (counter == NULL || counter->depth != depth || !counter->list) {
		tree->ordered_content = 1;
		return;
	}
	box->list_end = counter->value;
}

/*
 * Gives the count of a list whose box is taken from the tree the value its items left: the list's own attributes and its
 * children are as they were, and only its children changed the count (the items that change it from deeper stop the taking).
 */
static void
box_list_end_give(
	struct layout_tree *tree,
	const struct dom_element *element,
	const struct layout_box *box,
	int depth)
{
	struct layout_counter *counter;

	if (!box_list_element(&element->node))
		return;
	counter = box_counter_innermost(tree, NULL);
	if (counter != NULL && counter->depth == depth && counter->list)
		counter->value = box->list_end;
}

/* Appends a decimal number's digits (with the sign), at least a number of digits wide. */
static int
box_append_decimal(
	struct wb_units *text,
	int value,
	int width)
{
	char digits[16];
	uint64_t magnitude;
	size_t length;
	int error;

	magnitude = value < 0 ? (uint64_t)(-(int64_t)value) : (uint64_t)value;
	length = 0;
	do {
		digits[length++] = (char)('0' + (int)(magnitude % 10U));
		magnitude /= 10U;
	} while (magnitude != 0);
	while ((int)length < width)
		digits[length++] = '0';
	error = 0;
	if (value < 0)
		error = wb_units_append_code_point(text, '-');
	while (error == 0 && length > 0)
		error = wb_units_append_code_point(text, (uint32_t)digits[--length]);
	return error;
}

/* Appends a value in an alphabetic system of the given letters (a bijective count: a, b, ... z, aa, ab, ...). */
static int
box_append_alphabetic(
	struct wb_units *text,
	int value,
	const uint32_t *letters,
	int base)
{
	uint32_t digits[40];
	size_t length;
	int error;

	length = 0;
	while (value > 0 && length < 40U) {
		value--;
		digits[length++] = letters[value % base];
		value /= base;
	}
	error = 0;
	while (error == 0 && length > 0)
		error = wb_units_append_code_point(text, digits[--length]);
	return error;
}

/* Appends the decimal digits of a number as ideographs (cjk-decimal; a negative one in ASCII digits). */
static int
box_append_cjk_decimal(
	struct wb_units *text,
	int value)
{
	size_t at;
	int error;

	if (value < 0)
		return box_append_decimal(text, value, 0);

	/* The decimal digits, each as its ideograph. */
	at = text->length;
	error = box_append_decimal(text, value, 0);
	for (; error == 0 && at < text->length; at++)
		text->data[at] = box_ideograph_digits[text->data[at] - '0'];
	return error;
}

/*
 * Appends a number written with the names of its places, group by group of
 * four digits: each digit with its place, zeros and ones left out as the
 * style says, the group's name after it.  A number past the style's limit is
 * written in cjk-decimal.
 */
static int
box_append_cjk(
	struct wb_units *text,
	int value,
	const struct box_cjk_style *style)
{
	int64_t magnitude;
	int groups[3];
	int count;
	int group;
	int place;
	int digit;
	int divisor;
	int written;
	int begun;
	int pending;
	int leading;
	int drop;
	size_t at;
	int error;

	/* Zero has a character of its own. */
	if (value == 0)
		return wb_units_append_code_point(text, style->digits[0]);
	magnitude = value < 0 ? -(int64_t)value : (int64_t)value;
	if (magnitude > style->limit)
		return box_append_cjk_decimal(text, value);

	/* The sign. */
	error = 0;
	for (at = 0; value < 0 && error == 0 && style->negative[at] != 0U; at++)
		error = wb_units_append_code_point(text, style->negative[at]);

	/* The groups of four digits, the lowest first. */
	for (count = 0; magnitude != 0 && count < 3; count++) {
		groups[count] = (int)(magnitude % 10000);
		magnitude /= 10000;
	}

	/* Written from the highest. */
	written = 0;
	pending = 0;
	for (group = count - 1; error == 0 && group >= 0; group--) {
		if (groups[group] == 0) {
			pending = written;
			continue;
		}
		if (written && style->spaced)
			error = wb_units_append_code_point(text, ' ');

		/* The group's digits with their places. */
		begun = 0;
		divisor = 1000;
		for (place = 3; error == 0 && place >= 0; place--) {
			digit = groups[group] / divisor % 10;
			divisor /= 10;
			if (digit == 0) {
				if (written || begun)
					pending = 1;
				continue;
			}
			if (pending && style->zeros)
				error = wb_units_append_code_point(text, style->digits[0]);
			pending = 0;

			/* A one is left out before a place or a group's name, or only that of a leading ten. */
			leading = style->ten_omit && place == 1 && !written && !begun;
			drop = digit == 1 && (leading || (style->omit && (place != 0 || (group > 0 && groups[group] == 1))));
			if (error == 0 && !drop)
				error = wb_units_append_code_point(text, style->digits[digit]);
			if (error == 0 && place != 0)
				error = wb_units_append_code_point(text, style->places[place - 1]);
			begun = 1;
		}

		/* The group's name, and nothing is owed for the zeros that end it. */
		if (error == 0 && group > 0)
			error = wb_units_append_code_point(text, style->groups[group - 1]);
		written = 1;
		pending = 0;
	}
	return error;
}

/* Appends a number as the letters of an additive system, the greatest values first. */
static int
box_append_additive(
	struct wb_units *text,
	int value,
	const struct box_additive *table)
{
	size_t at;
	int error;

	error = 0;
	for (; error == 0 && table->value != 0; table++) {
		while (error == 0 && value >= table->value) {
			for (at = 0; error == 0 && at < 3U && table->letters[at] != 0U; at++)
				error = wb_units_append_code_point(text, table->letters[at]);
			value -= table->value;
		}
	}
	return error;
}

/* Appends a number from 1 to 10999 in Hebrew letters: the thousands as a number followed by a geresh, then the rest. */
static int
box_append_hebrew(
	struct wb_units *text,
	int value)
{
	int error;

	if (value < 1 || value > 10999)
		return box_append_decimal(text, value, 0);

	/* The thousands. */
	error = 0;
	if (value >= 1000) {
		error = box_append_additive(text, value / 1000, box_hebrew);
		if (error == 0)
			error = wb_units_append_code_point(text, 0x05f3U);
		value %= 1000;
	}
	if (error != 0)
		return error;
	return box_append_additive(text, value, box_hebrew);
}

/* Appends a number from 1 to 9999 in Armenian letters: nine letters from first for each of the four places. */
static int
box_append_armenian(
	struct wb_units *text,
	int value,
	uint16_t first)
{
	int place;
	int divisor;
	int digit;
	int error;

	if (value < 1 || value > 9999)
		return box_append_decimal(text, value, 0);
	error = 0;
	divisor = 1000;
	for (place = 3; error == 0 && place >= 0; place--) {
		digit = value / divisor % 10;
		divisor /= 10;
		if (digit != 0)
			error = wb_units_append_code_point(text, (uint32_t)(first + place * 9 + digit - 1));
	}
	return error;
}

/*
 * Appends a number in the Ethiopic numerals (CSS Counter Styles 3 section
 * 7.2): pairs of digits, each followed by the sign of a hundred (odd pairs)
 * or of ten thousand (even ones), a one left out where the sign says it.
 */
static int
box_append_ethiopic(
	struct wb_units *text,
	int value)
{
	int pairs[5];
	int count;
	int index;
	int pair;
	int drop;
	int error;

	if (value < 1)
		return box_append_decimal(text, value, 0);
	if (value == 1)
		return wb_units_append_code_point(text, 0x1369U);

	/* The pairs of digits, the lowest first. */
	for (count = 0; value != 0 && count < 5; count++) {
		pairs[count] = value % 100;
		value /= 100;
	}

	/* Written from the highest: the tens, the units and the sign of the pair's place. */
	error = 0;
	for (index = count - 1; error == 0 && index >= 0; index--) {
		pair = pairs[index];
		drop = pair == 0 || (pair == 1 && (index == count - 1 || index % 2 == 1));
		if (!drop && pair >= 10)
			error = wb_units_append_code_point(text, (uint32_t)(0x1372 + pair / 10 - 1));
		if (error == 0 && !drop && pair % 10 != 0)
			error = wb_units_append_code_point(text, (uint32_t)(0x1369 + pair % 10 - 1));
		if (error == 0 && index % 2 == 1 && pair != 0)
			error = wb_units_append_code_point(text, 0x137bU);
		if (error == 0 && index % 2 == 0 && index != 0)
			error = wb_units_append_code_point(text, 0x137cU);
	}
	return error;
}

/*
 * The character that ends a numbered marker of a counter style, and whether
 * no space follows it: an ideographic comma for the ideographs and the kana,
 * a comma for the Korean styles, a slash for Ethiopic numerals, a preface
 * colon for the Ethiopic letters, and a period for the rest.
 */
static uint32_t
box_counter_suffix(
	int counter_style,
	int *tight)
{
	*tight = 0;
	switch (counter_style) {
	case CSS_COUNTER_STYLE_KOREAN_HANGUL_FORMAL:
	case CSS_COUNTER_STYLE_KOREAN_HANJA_INFORMAL:
	case CSS_COUNTER_STYLE_KOREAN_HANJA_FORMAL:
		return ',';
	case CSS_COUNTER_STYLE_ETHIOPIC_NUMERIC:
		return '/';
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME:
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_AM:
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ER:
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ET:
		*tight = 1;
		return 0x1366U;
	default:
		break;
	}
	if (counter_style >= CSS_COUNTER_STYLE_CJK_DECIMAL && counter_style < CSS_COUNTER_STYLE_DIGITS) {
		*tight = 1;
		return 0x3001U;
	}
	return '.';
}

/*
 * Turns round each run of Hebrew letters (and their gereshes) in a marker's
 * characters: the marker is drawn from left to right as it stands, and these
 * read from the right.
 */
static void
box_marker_visual(
	struct wb_units *text)
{
	uint16_t unit;
	size_t start;
	size_t end;
	size_t low;
	size_t high;

	for (start = 0; start < text->length; start = end) {
		/* The run of them that starts here, if any. */
		end = start;
		while (end < text->length && ((text->data[end] >= 0x05d0U && text->data[end] <= 0x05eaU) || text->data[end] == 0x05f3U || text->data[end] == 0x05f4U))
			end++;
		if (end == start) {
			end++;
			continue;
		}

		/* Turned round where it stands. */
		for (low = start, high = end - 1U; low < high; low++, high--) {
			unit = text->data[low];
			text->data[low] = text->data[high];
			text->data[high] = unit;
		}
	}
}

/* Appends a value in a counter style (a value out of the style's range is drawn as a decimal one). */
static int
box_counter_format(
	struct wb_units *text,
	int value,
	int counter_style)
{
	static const struct {
		int value;
		const char *letters;
	} romans[13] = {
		{ 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" }, { 100, "c" }, { 90, "xc" }, { 50, "l" },
		{ 40, "xl" }, { 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" }
	};
	uint32_t letters[48];
	uint32_t moved;
	size_t entry;
	size_t at;
	char letter;
	int error;
	int remaining;

	/* The decimal digits as those of another script, after the minus sign. */
	if (counter_style >= CSS_COUNTER_STYLE_DIGITS) {
		at = text->length;
		error = box_append_decimal(text, value, 0);
		for (; error == 0 && at < text->length; at++) {
			if (text->data[at] >= '0' && text->data[at] <= '9')
				text->data[at] = (uint16_t)(counter_style - CSS_COUNTER_STYLE_DIGITS + text->data[at] - '0');
		}
		return error;
	}

	switch (counter_style) {
	case CSS_COUNTER_STYLE_DECIMAL_LEADING_ZERO:
		/* The sign counts among the two. */
		return box_append_decimal(text, value, value < 0 ? 1 : 2);
	case CSS_COUNTER_STYLE_LOWER_ROMAN:
	case CSS_COUNTER_STYLE_UPPER_ROMAN:
		if (value < 1 || value > 3999)
			return box_append_decimal(text, value, 0);
		error = 0;
		remaining = value;
		for (entry = 0; error == 0 && entry < 13U; entry++) {
			while (error == 0 && remaining >= romans[entry].value) {
				for (at = 0; error == 0 && romans[entry].letters[at] != '\0'; at++) {
					letter = romans[entry].letters[at];
					if (counter_style == CSS_COUNTER_STYLE_UPPER_ROMAN)
						letter = (char)(letter - 'a' + 'A');
					error = wb_units_append_code_point(text, (uint32_t)letter);
				}
				remaining -= romans[entry].value;
			}
		}
		return error;
	case CSS_COUNTER_STYLE_LOWER_ALPHA:
	case CSS_COUNTER_STYLE_UPPER_ALPHA:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		for (entry = 0; entry < 26U; entry++)
			letters[entry] = (uint32_t)(entry + (counter_style == CSS_COUNTER_STYLE_UPPER_ALPHA ? 'A' : 'a'));
		return box_append_alphabetic(text, value, letters, 26);
	case CSS_COUNTER_STYLE_LOWER_GREEK:
		if (value < 1)
			return box_append_decimal(text, value, 0);

		/* Alpha to rho, then sigma to omega (the final sigma is not a letter of the count). */
		for (entry = 0; entry < 24U; entry++)
			letters[entry] = (uint32_t)(entry < 17U ? 0x03b1U + entry : 0x03c3U + (entry - 17U));
		return box_append_alphabetic(text, value, letters, 24);
	case CSS_COUNTER_STYLE_HIRAGANA:
	case CSS_COUNTER_STYLE_KATAKANA:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		moved = counter_style == CSS_COUNTER_STYLE_KATAKANA ? 0x3060U : 0x3000U;
		for (entry = 0; entry < sizeof(box_kana); entry++)
			letters[entry] = moved + box_kana[entry];
		return box_append_alphabetic(text, value, letters, (int)sizeof(box_kana));
	case CSS_COUNTER_STYLE_HIRAGANA_IROHA:
	case CSS_COUNTER_STYLE_KATAKANA_IROHA:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		moved = counter_style == CSS_COUNTER_STYLE_KATAKANA_IROHA ? 0x3060U : 0x3000U;
		for (entry = 0; entry < sizeof(box_iroha); entry++)
			letters[entry] = moved + box_iroha[entry];
		return box_append_alphabetic(text, value, letters, (int)sizeof(box_iroha));
	case CSS_COUNTER_STYLE_CJK_IDEOGRAPHIC:
		return box_append_cjk(text, value, &box_trad_informal);
	case CSS_COUNTER_STYLE_SIMP_CHINESE_INFORMAL:
		return box_append_cjk(text, value, &box_simp_informal);
	case CSS_COUNTER_STYLE_SIMP_CHINESE_FORMAL:
		return box_append_cjk(text, value, &box_simp_formal);
	case CSS_COUNTER_STYLE_TRAD_CHINESE_FORMAL:
		return box_append_cjk(text, value, &box_trad_formal);
	case CSS_COUNTER_STYLE_JAPANESE_INFORMAL:
		return box_append_cjk(text, value, &box_japanese_informal);
	case CSS_COUNTER_STYLE_JAPANESE_FORMAL:
		return box_append_cjk(text, value, &box_japanese_formal);
	case CSS_COUNTER_STYLE_KOREAN_HANGUL_FORMAL:
		return box_append_cjk(text, value, &box_korean_hangul);
	case CSS_COUNTER_STYLE_KOREAN_HANJA_INFORMAL:
		return box_append_cjk(text, value, &box_korean_hanja_informal);
	case CSS_COUNTER_STYLE_KOREAN_HANJA_FORMAL:
		return box_append_cjk(text, value, &box_korean_hanja_formal);
	case CSS_COUNTER_STYLE_CJK_EARTHLY_BRANCH:
		if (value < 1 || value > 12)
			return box_append_cjk_decimal(text, value);
		return wb_units_append_code_point(text, box_earthly_branches[value - 1]);
	case CSS_COUNTER_STYLE_CJK_HEAVENLY_STEM:
		if (value < 1 || value > 10)
			return box_append_cjk_decimal(text, value);
		return wb_units_append_code_point(text, box_heavenly_stems[value - 1]);
	case CSS_COUNTER_STYLE_CJK_DECIMAL:
		return box_append_cjk_decimal(text, value);
	case CSS_COUNTER_STYLE_HEBREW:
		return box_append_hebrew(text, value);
	case CSS_COUNTER_STYLE_ARMENIAN:
		return box_append_armenian(text, value, 0x0531U);
	case CSS_COUNTER_STYLE_LOWER_ARMENIAN:
		return box_append_armenian(text, value, 0x0561U);
	case CSS_COUNTER_STYLE_GEORGIAN:
		if (value < 1 || value > 19999)
			return box_append_decimal(text, value, 0);
		return box_append_additive(text, value, box_georgian);
	case CSS_COUNTER_STYLE_ETHIOPIC_NUMERIC:
		return box_append_ethiopic(text, value);
	case CSS_COUNTER_STYLE_HANGUL:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		return box_append_alphabetic(text, value, box_hangul, 14);
	case CSS_COUNTER_STYLE_HANGUL_CONSONANT:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		return box_append_alphabetic(text, value, box_hangul_consonants, 14);
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		return box_append_alphabetic(text, value, box_halehame, 26);
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_AM:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		return box_append_alphabetic(text, value, box_halehame_am, 33);
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ER:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		return box_append_alphabetic(text, value, box_halehame_ti_er, 31);
	case CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ET:
		if (value < 1)
			return box_append_decimal(text, value, 0);
		return box_append_alphabetic(text, value, box_halehame_ti_et, 34);
	case CSS_COUNTER_STYLE_DISC:
		return wb_units_append_code_point(text, 0x2022U);
	case CSS_COUNTER_STYLE_CIRCLE:
		return wb_units_append_code_point(text, 0x25e6U);
	case CSS_COUNTER_STYLE_SQUARE:
		return wb_units_append_code_point(text, 0x25aaU);
	case CSS_COUNTER_STYLE_DISCLOSURE_OPEN:
		return wb_units_append_code_point(text, 0x25beU);
	case CSS_COUNTER_STYLE_DISCLOSURE_CLOSED:
		return wb_units_append_code_point(text, 0x25b8U);
	case CSS_COUNTER_STYLE_NONE:
		return 0;
	default:
		return box_append_decimal(text, value, 0);
	}
}

/* Appends the quote of a nesting level, the opening one or the closing one (none appends nothing; auto is the curly quotes). */
static int
box_quote_append(
	struct wb_units *text,
	const struct css_style *style,
	int level,
	int open)
{
	const struct css_quotes *quotes;
	size_t pair;
	size_t index;
	int error;

	quotes = style->quotes;
	if (quotes == NULL) {
		if (level == 0)
			return wb_units_append_code_point(text, open ? 0x201cU : 0x201dU);
		return wb_units_append_code_point(text, open ? 0x2018U : 0x2019U);
	}
	if (quotes->count == 0)
		return 0;
	pair = (size_t)level;
	if (pair > quotes->count / 2U - 1U)
		pair = quotes->count / 2U - 1U;
	error = 0;
	for (index = 0; error == 0 && index < quotes->strings[pair * 2U + (open ? 0U : 1U)]->length; index++)
		error = wb_units_append_code_point(text, vm_string_at(quotes->strings[pair * 2U + (open ? 0U : 1U)], index));
	return error;
}

/*
 * Builds the boxes of an element of display: contents, which has none of its own, under the box around it: its ::before's, its
 * children's and its ::after's.  An element that shows something in place of its children (an <img>, a control, a line break,
 * a part of a drawing) has no ::before nor ::after.
 */
static int
box_build_contents(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *style,
	struct layout_box *parent,
	int depth)
{
	int generates;
	int childless;
	int line_break;
	int error;

	/* Whether it is an element that may have generated content. */
	generates = 1;
	childless = layout_element_childless(element, 0);
	line_break = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BR);
	if (childless || line_break || element->ns == DOM_NS_SVG)
		generates = 0;

	/* The ::before goes ahead of the children. */
	if (generates) {
		error = box_build_pseudo(tree, css, element, style, parent, CSS_PSEUDO_ELEMENT_BEFORE, depth);
		if (error != 0)
			return error;
	}

	/* The children, as those of an element with a box. */
	error = box_build_children(tree, css, &element->node, style, parent, depth + 1);
	if (error != 0)
		return error;

	/* The ::after goes behind them. */
	if (generates) {
		error = box_build_pseudo(tree, css, element, style, parent, CSS_PSEUDO_ELEMENT_AFTER, depth);
		if (error != 0)
			return error;
	}

	/* Succeeded: the box around the element holds what it shows. */
	return 0;
}

/*
 * Builds the ::backdrop box of an element in the top layer (a modal dialog, an open popover, or one a transition keeps
 * there) when some rule names it: an empty block under the element's parent, just before the element's box, so that it
 * is drawn under the element and over the rest of the page.  Like the element, it is in the top layer (its overlay is auto).
 */
static int
box_build_backdrop(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *element_style,
	struct layout_box *parent)
{
	struct css_style *style;
	struct layout_box *generated;
	int error;

	/* Only an element in the top layer has one, and only when some rule names it (one with none has nothing running). */
	if ((element_style->pseudo_elements & (1 << CSS_PSEUDO_ELEMENT_BACKDROP)) == 0 ||
	    (element->popover_open == 0 && element_style->overlay == 0)) {
		css_engine_forget_pseudo(css, element, CSS_PSEUDO_ELEMENT_BACKDROP);
		return 0;
	}

	/* Its style, inherited from the element's. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = css_engine_compute_pseudo(css, element, CSS_PSEUDO_ELEMENT_BACKDROP, element_style, style);
	if (error != 0 || style->display == CSS_DISPLAY_NONE) {
		free(style);
		return error;
	}

	/* A block out of the flow, in the top layer. */
	style->display = CSS_DISPLAY_BLOCK;
	if (style->position != CSS_POSITION_ABSOLUTE)
		style->position = CSS_POSITION_FIXED;
	style->overlay = 1;
	generated = box_new(tree, LAYOUT_BLOCK, NULL, style, box_writable(style, NULL, parent, 0, 1, CSS_FLOAT_NONE, 0));
	free(style);
	if (generated == NULL)
		return ENOMEM;
	generated->out_of_flow = 1;
	generated->pseudo = CSS_PSEUDO_ELEMENT_BACKDROP;
	box_append(parent, generated);
	return 0;
}

/*
 * Builds an element's ::before or ::after box as the last child so far of
 * the element's box (or of the one its children's go to, for an element of
 * display: contents): a box of its display with its content as text and the
 * pictures of its url() items, when some rule gives it content.  It
 * inherits from the element's style (from).  The boxes belong to no node.
 */
static int
box_build_pseudo(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *from,
	struct layout_box *box,
	int pseudo,
	int depth)
{
	struct css_style *style;
	struct css_style bare;
	const struct css_style *own;
	struct layout_box *generated;
	const struct css_content_item *item;
	struct wb_units text;
	struct layout_counter *counter;
	size_t index;
	int out_of_flow;
	int floating;
	int atomic;
	int kind;
	int list_value;
	int error;

	/* Only a pseudo-element some rule names is styled (one with none has nothing running). */
	if ((from->pseudo_elements & (1 << pseudo)) == 0) {
		css_engine_forget_pseudo(css, element, pseudo);
		return 0;
	}

	/* Its style, inherited from the element's. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = css_engine_compute_pseudo(css, element, pseudo, from, style);
	if (error != 0) {
		free(style);
		return error;
	}

	/* No content, or display: none, makes no box; nor does a table column, which shows no content. */
	if (style->content_kind == CSS_CONTENT_NONE || style->display == CSS_DISPLAY_NONE || style->display == CSS_DISPLAY_TABLE_COLUMN) {
		free(style);
		return 0;
	}

	/* The pseudo-element's own counters; they stay in scope for the element's children, and go with the element. */
	box_counters_apply(tree, NULL, style, depth + 1);

	/* Captures the pseudo-element's own list-item count without disturbing the host element's count. */
	list_value = 0;
	if (css_style_list_item(style)) {
		counter = box_counter_innermost(tree, NULL);
		if (counter != NULL)
			list_value = counter->value;
	}

	/* The box's style: the pseudo-element's, or for display: contents a plain inline box's, but for the animations (which reuse asks for). */
	own = style;
	if (style->display == CSS_DISPLAY_CONTENTS) {
		box_anonymous_style(box->style, &bare);
		bare.display = CSS_DISPLAY_INLINE;
		bare.animation_name = style->animation_name;
		bare.animation_tree = style->animation_tree;
		bare.animation_more = style->animation_more;
		own = &bare;
	}

	/* The box: inline, or a block (out of the flow, or floating, as an element's). */
	kind = LAYOUT_BLOCK;
	if (own->display == CSS_DISPLAY_INLINE)
		kind = LAYOUT_INLINE;
	out_of_flow = own->position == CSS_POSITION_ABSOLUTE || own->position == CSS_POSITION_FIXED;
	floating = !out_of_flow ? own->float_side : CSS_FLOAT_NONE;
	atomic = !out_of_flow && floating == CSS_FLOAT_NONE &&
	    (own->display == CSS_DISPLAY_INLINE_BLOCK || own->display == CSS_DISPLAY_INLINE_TABLE ||
	     own->display == CSS_DISPLAY_INLINE_GRID || own->display == CSS_DISPLAY_INLINE_FLEX);
	generated = box_new(tree, kind, NULL, own, box_writable(own, NULL, box, 0, out_of_flow, floating, atomic));
	if (generated == NULL) {
		free(style);
		return ENOMEM;
	}

	/* Out of the flow, or floating, as an element's box would be; otherwise an inline block is atomic. */
	if (out_of_flow) {
		generated->kind = LAYOUT_BLOCK;
		generated->out_of_flow = 1;
	} else if (floating != CSS_FLOAT_NONE) {
		generated->kind = LAYOUT_BLOCK;
		generated->floating = floating;
	} else if (atomic) {
		generated->atomic = 1;
	}

	/* The box goes into the element's. */
	generated->pseudo = pseudo;

	/* In the box of another element, it is not that element's ::before or ::after. */
	if (box->node != &element->node) {
		generated->pseudo = LAYOUT_PSEUDO_CONTENTS;
		generated->contents_of = element;
	}
	box_append(box, generated);

	/*
	 * The content in order: the items' strings and attributes' values, the counters' numbers and the quotes are joined
	 * into a text, which a picture (url()) ends and follows.
	 */
	wb_units_init(&text);
	error = 0;
	for (index = 0; index < style->content->count && error == 0; index++) {
		item = &style->content->items[index];
		if (item->is_alt)
			continue;

		/* A picture: the text before it gets its box, then the picture's. */
		if (item->kind == CSS_CONTENT_ITEM_URL) {
			error = box_pseudo_text(tree, generated, style, &text);
			if (error == 0)
				error = box_pseudo_image(tree, generated, style, item->text, item->density);
			continue;
		}

		/* The other items add characters. */
		error = box_content_item_text(tree, element, style, item, &text);
	}

	/* Memory ran out on the way. */
	if (error != 0) {
		wb_units_release(&text);
		free(style);
		return error;
	}

	/* The text left after the last picture. */
	error = box_pseudo_text(tree, generated, style, &text);
	if (error != 0) {
		wb_units_release(&text);
		free(style);
		return error;
	}

	/* The text and the style were copied into the boxes. */
	wb_units_release(&text);
	free(style);

	/* An inline list item's marker starts its content. */
	error = box_inline_marker(tree, generated, list_value);
	if (error != 0)
		return error;

	/* A block around text needs the fix-ups of any block. */
	error = box_fix_children(tree, generated);
	if (error != 0)
		return error;

	/* Gives a list-item pseudo-element its bullet or number marker. */
	if (generated->style->display == CSS_DISPLAY_LIST_ITEM) {
		error = box_marker(tree, generated, list_value);
		if (error != 0)
			return error;
	}

	/* Succeeded: the pseudo-element's box is built. */
	return 0;
}

/*
 * Adds the characters one item of generated content writes: a string, an
 * attribute's value, a counter's number (or every one of the name in scope),
 * or a quote of the style (which moves the quote depth).  A url() and the
 * other items add nothing here.  Returns 0, or ENOMEM.
 */
static int
box_content_item_text(
	struct layout_tree *tree,
	const struct dom_element *element,
	const struct css_style *style,
	const struct css_content_item *item,
	struct wb_units *text)
{
	const struct vm_string *part;
	const struct vm_string *key;
	const struct dom_attribute *attribute;
	struct layout_counter *counter;
	uint16_t unit;
	size_t position;
	size_t unit_at;
	size_t found;
	int error;

	/* A counter's number (0 when none is in scope), or every one in scope of the name joined by the separator. */
	error = 0;
	if (item->kind == CSS_CONTENT_ITEM_COUNTER || item->kind == CSS_CONTENT_ITEM_COUNTERS) {
		key = box_counter_key(item->text);
		tree->counter_read = 1;
		box_counter_read_note(tree, key);
		if (item->kind == CSS_CONTENT_ITEM_COUNTER) {
			counter = box_counter_innermost(tree, key);
			return box_counter_format(text, counter != NULL ? counter->value : 0, item->counter_style);
		}
		found = 0;
		for (position = 0; position < tree->counter_count && error == 0; position++) {
			if (!box_counter_named(&tree->counters[position], key))
				continue;
			if (found > 0) {
				for (unit_at = 0; unit_at < item->separator->length && error == 0; unit_at++) {
					unit = vm_string_at(item->separator, unit_at);
					error = wb_units_append(text, &unit, 1);
				}
			}
			if (error == 0)
				error = box_counter_format(text, tree->counters[position].value, item->counter_style);
			found++;
		}
		if (found == 0 && error == 0)
			error = box_counter_format(text, 0, item->counter_style);
		return error;
	}

	/* The quotes: an opening one is one level in, a closing one is one level out (when there is a level). */
	if (item->kind == CSS_CONTENT_ITEM_OPEN_QUOTE || item->kind == CSS_CONTENT_ITEM_NO_OPEN_QUOTE) {
		tree->ordered_content = 1;
		if (item->kind == CSS_CONTENT_ITEM_OPEN_QUOTE)
			error = box_quote_append(text, style, tree->quote_depth, 1);
		tree->quote_depth++;
		return error;
	}
	if (item->kind == CSS_CONTENT_ITEM_CLOSE_QUOTE || item->kind == CSS_CONTENT_ITEM_NO_CLOSE_QUOTE) {
		tree->ordered_content = 1;
		if (tree->quote_depth > 0) {
			tree->quote_depth--;
			if (item->kind == CSS_CONTENT_ITEM_CLOSE_QUOTE)
				error = box_quote_append(text, style, tree->quote_depth, 0);
		}
		return error;
	}

	/* A string or an attribute's value adds its characters; a missing attribute adds nothing. */
	if (item->kind != CSS_CONTENT_ITEM_STRING && item->kind != CSS_CONTENT_ITEM_ATTR)
		return 0;
	part = item->text;
	if (item->kind == CSS_CONTENT_ITEM_ATTR) {
		part = NULL;
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, item->text);
		if (attribute != NULL)
			part = attribute->value;
	}
	if (part == NULL)
		return 0;
	for (position = 0; position < part->length && error == 0; position++) {
		unit = vm_string_at(part, position);
		error = wb_units_append(text, &unit, 1);
	}
	return error;
}

/* Adds the text gathered for a pseudo-element's box as a text box of it, if there is any, and empties it. */
static int
box_pseudo_text(
	struct layout_tree *tree,
	struct layout_box *generated,
	const struct css_style *style,
	struct wb_units *text)
{
	struct layout_box *text_box;
	uint16_t *units;

	/* Nothing gathered makes no box. */
	if (text->length == 0)
		return 0;

	/* The characters, copied into the tree's arena. */
	units = wb_arena_alloc(&tree->arena, text->length * sizeof(uint16_t));
	if (units == NULL)
		return ENOMEM;
	memcpy(units, text->data, text->length * sizeof(uint16_t));

	/* The text box takes the pseudo-element's style. */
	text_box = box_new(tree, LAYOUT_TEXT, NULL, style, LAYOUT_WRITABLE_NO);
	if (text_box == NULL)
		return ENOMEM;

	/* It shows the characters, inside the pseudo-element's box. */
	text_box->text = units;
	text_box->text_length = text->length;
	box_append(generated, text_box);

	/* The next text starts empty. */
	wb_units_clear(text);

	/* Succeeded: the text has its box. */
	return 0;
}

/*
 * Adds the picture a url() of a pseudo-element's content names to its box,
 * as an inline replaced box of its natural size.  A picture that cannot be
 * had still has its box, which is empty.
 */
static int
box_pseudo_image(
	struct layout_tree *tree,
	struct layout_box *generated,
	const struct css_style *style,
	const struct vm_string *url,
	float density)
{
	struct css_style made;
	struct layout_box *picture;

	/* An anonymous inline box's style: what it inherits, and the zoom its natural size is under. */
	box_anonymous_style(style, &made);
	made.display = CSS_DISPLAY_INLINE;
	made.zoom_eff = style->zoom_eff;

	/* The box, which belongs to no node. */
	picture = box_new(tree, LAYOUT_REPLACED, NULL, &made, box_writable(&made, NULL, generated, 1, 0, CSS_FLOAT_NONE, 0));
	if (picture == NULL)
		return ENOMEM;

	/* It shows the image at its selected resolution (1x when not from image-set). */
	picture->replaced = 1;
	picture->image_density = density > 0.0f ? density : 1.0f;
	if (tree->url_lookup != NULL && url != NULL)
		picture->image = tree->url_lookup(tree->image_context, tree->document, url);
	box_append(generated, picture);

	/* Succeeded: the picture has its box. */
	return 0;
}

/* Tells whether an HTML <img> declares any image source via attributes, <picture> <source>, or content: url(). */
static int
box_img_has_source(
	const struct dom_element *element,
	const struct css_style *style)
{
	const struct dom_node *child;
	const struct vm_string *value;
	int in_picture;
	int is_source;

	/* Direct src, srcset, or content: url() supplies a source. */
	value = dom_attribute_ascii(element, "src");
	if (value != NULL)
		return 1;
	value = dom_attribute_ascii(element, "srcset");
	if (value != NULL)
		return 1;
	value = layout_content_url(element, style);
	if (value != NULL)
		return 1;

	/* Inside a <picture>, any preceding <source> element supplies candidate sources. */
	in_picture = 0;
	if (element->node.parent != NULL)
		in_picture = dom_element_is(element->node.parent, DOM_NS_HTML, DOM_TAG_PICTURE);
	if (in_picture != 0) {
		/* Scans preceding siblings inside <picture> for a <source> candidate. */
		for (child = element->node.parent->first_child; child != NULL && child != &element->node; child = child->next) {
			is_source = dom_element_is(child, DOM_NS_HTML, DOM_TAG_SOURCE);
			if (is_source != 0)
				return 1;
		}
	}

	/* No source attribute or candidate element exists. */
	return 0;
}

/* Builds the floated 16px broken-image icon and anonymous alternative-text box under a broken <img> block. */
static int
box_build_broken_alt(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *style,
	const struct vm_string *text)
{
	struct css_style made;
	struct layout_box *icon;
	struct layout_box *text_box;
	uint16_t *units;
	size_t length;
	size_t index;
	int side;

	/* Builds the floated anonymous replaced icon box on the inline-start side. */
	box_anonymous_style(style, &made);
	side = CSS_FLOAT_LEFT;
	if (style->direction == CSS_DIRECTION_RTL)
		side = CSS_FLOAT_RIGHT;
	made.display = CSS_DISPLAY_BLOCK;
	made.float_side = side;
	made.zoom_eff = style->zoom_eff;
	icon = box_new(tree, LAYOUT_BLOCK, NULL, &made, box_writable(&made, NULL, box, 1, 0, side, 0));
	if (icon == NULL)
		return ENOMEM;
	icon->replaced = 1;
	icon->floating = side;
	icon->broken = 1;
	icon->image_density = 1.0f;
	icon->natural_width = layout_from_px(16.0f * made.zoom_eff);
	icon->natural_height = layout_from_px(16.0f * made.zoom_eff);
	box_append(box, icon);

	/* Copies the alternative text units once into the layout arena. */
	length = (size_t)text->length;
	if (length > SIZE_MAX / sizeof(uint16_t))
		return ENOMEM;
	units = wb_arena_alloc(&tree->arena, length * sizeof(uint16_t));
	if (units == NULL)
		return ENOMEM;
	for (index = 0; index < length; index++)
		units[index] = vm_string_at(text, index);

	/* Creates the anonymous text box inheriting the image's computed text style. */
	text_box = box_new(tree, LAYOUT_TEXT, NULL, style, LAYOUT_WRITABLE_NO);
	if (text_box == NULL)
		return ENOMEM;
	text_box->text = units;
	text_box->text_length = length;
	box_append(box, text_box);

	/* Succeeded: the broken image's icon and alternative text boxes are appended. */
	return 0;
}

/* Sets a length to pixels. */
static void
box_transition_px(
	struct css_length *length,
	layout_unit value)
{
	length->unit = CSS_UNIT_PX;
	length->value = layout_to_px(value);
	length->offset = 0.0f;
}

/*
 * Makes the box of one pseudo-element of the view transition tree below a parent box: its style from the
 * rules for the pseudo-element of the name, the style it inherits from the parent pseudo-element's, and out of
 * the flow when it is positioned.  Returns it (NULL: it has none, or memory ran out, told by *error).
 */
static struct layout_box *
box_transition_pseudo(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *parent,
	const struct css_style *parent_style,
	int pseudo,
	const struct layout_transition_name *name,
	int siblings,
	struct css_style *style,
	int *error)
{
	struct layout_box *box;
	int serial;

	serial = name != NULL ? (int)name->serial : 0;
	*error = css_engine_compute_vt_pseudo(css, element, pseudo, name != NULL ? name->name : NULL, name != NULL ? name->classes : NULL, siblings,
	    serial, parent_style, style);
	if (*error != 0)
		return NULL;

	/* A script's animation of the pseudo-element has the last word. */
	if (name != NULL && pseudo >= CSS_PSEUDO_ELEMENT_VT_GROUP && pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW &&
	    name->animated[pseudo - CSS_PSEUDO_ELEMENT_VT_GROUP][0] != '\0') {
		*error = css_engine_apply_text(css, style, parent_style, name->animated[pseudo - CSS_PSEUDO_ELEMENT_VT_GROUP]);
		if (*error != 0)
			return NULL;
	}
	if (style->display == CSS_DISPLAY_NONE)
		return NULL;
	box = box_new(tree, LAYOUT_BLOCK, NULL, style, LAYOUT_WRITABLE_YES);
	if (box == NULL) {
		*error = ENOMEM;
		return NULL;
	}
	box->vt_tree = 1;
	box->vt_pseudo = CSS_PSEUDO_NAMED(pseudo, serial);
	if (style->position == CSS_POSITION_ABSOLUTE || style->position == CSS_POSITION_FIXED)
		box->out_of_flow = 1;
	box_append(parent, box);
	return box;
}

/*
 * Ends the animations of the pseudo-elements of a name from a kind down (the group, pair, old and new ones), which make no box
 * as the one above them makes none.
 */
static void
box_transition_forget(
	struct css_engine *css,
	const struct dom_element *element,
	const struct layout_transition_name *name,
	int from)
{
	int pseudo;

	for (pseudo = from; pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW; pseudo++)
		css_engine_forget_pseudo(css, element, CSS_PSEUDO_NAMED(pseudo, name->serial));
}

/* Ends the animations of the pseudo-elements of every name of a transition. */
static void
box_transition_forget_names(
	struct css_engine *css,
	const struct dom_element *element,
	const struct layout_transition *transition)
{
	size_t index;

	for (index = 0; index < transition->count; index++)
		box_transition_forget(css, element, &transition->names[index], CSS_PSEUDO_ELEMENT_VT_GROUP);
}

/*
 * Puts the ::view-transition box in the viewport, where it stays as the page scrolls: that is its containing block whatever its
 * position is, and one in the flow fills it from its corner.
 */
static int
box_transition_hold(
	struct layout_tree *tree,
	struct layout_box *top)
{
	struct css_style *own;
	int side;

	/* A fixed one is there already. */
	if (top->style->position == CSS_POSITION_FIXED)
		return 0;
	own = layout_style_w(tree, top);
	if (own == NULL)
		return ENOMEM;

	/* A box of the flow has no offsets of its own. */
	if (own->position != CSS_POSITION_ABSOLUTE) {
		for (side = 0; side < 4; side++)
			box_transition_px(&own->offset[side], 0);
	}

	/* Held: a fixed box. */
	own->position = CSS_POSITION_FIXED;
	top->out_of_flow = 1;
	return 0;
}

/*
 * Builds the view transition's pseudo-element tree as the last child of the root's box (box.c's ::after way):
 * ::view-transition, and for each name its group, image pair and old and new images.  A group's size and place are
 * what its rules and animations give it; an image is the group's width and as high as its picture is.
 */
static int
box_build_transition(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *root)
{
	const struct layout_transition *transition;
	const struct layout_transition_name *name;
	struct css_style *root_style;
	struct css_style *group_style;
	struct css_style *pair_style;
	struct css_style *image_style;
	struct css_style *image_own;
	struct layout_box *top;
	struct layout_box *group;
	struct layout_box *pair;
	struct layout_box *image;
	const struct layout_rect *rect;
	size_t index;
	int error;
	int which;
	float picture_width;
	float picture_height;
	float group_width;
	float group_height;
	size_t first_group;
	size_t last_group;
	int siblings;

	transition = tree->transition;

	first_group = transition->count;
	last_group = 0;
	for (index = 0; index < transition->count; index++) {
		if (!transition->names[index].has_old && !transition->names[index].has_new)
			continue;
		if (first_group == transition->count)
			first_group = index;
		last_group = index;
	}
	root_style = malloc(4U * sizeof(*root_style));
	if (root_style == NULL)
		return ENOMEM;
	group_style = root_style + 1;
	pair_style = root_style + 2;
	image_style = root_style + 3;
	error = 0;
	top = box_transition_pseudo(tree, css, element, root, root->style, CSS_PSEUDO_ELEMENT_VT_ROOT, NULL, CSS_VT_FIRST | CSS_VT_LAST, root_style, &error);
	if (top != NULL) {
		error = box_transition_hold(tree, top);
		if (error != 0) {
			free(root_style);
			return error;
		}
	} else if (error == 0) {
		box_transition_forget_names(css, element, transition);
	}
	for (index = 0; top != NULL && error == 0 && index < transition->count; index++) {
		name = &transition->names[index];
		if (!name->has_old && !name->has_new)
			continue;

		/* Its place among the groups. */
		siblings = 0;
		if (index == first_group)
			siblings |= CSS_VT_FIRST;
		if (index == last_group)
			siblings |= CSS_VT_LAST;

		/* The group, whose size and place its rules and animations give. */
		group = box_transition_pseudo(tree, css, element, top, root_style, CSS_PSEUDO_ELEMENT_VT_GROUP, name, siblings, group_style, &error);
		if (group == NULL) {
			box_transition_forget(css, element, name, CSS_PSEUDO_ELEMENT_VT_PAIR);
			continue;
		}
		rect = name->has_new ? &name->new_rect : &name->old_rect;
		group_width = group->style->width.unit == CSS_UNIT_PX ? group->style->width.value : layout_to_px(rect->width);
		group_height = group->style->height.unit == CSS_UNIT_PX ? group->style->height.value : layout_to_px(rect->height);

		/* The pair holds the two images. */
		pair = box_transition_pseudo(tree, css, element, group, group->style, CSS_PSEUDO_ELEMENT_VT_PAIR, name, CSS_VT_FIRST | CSS_VT_LAST, pair_style, &error);
		if (pair == NULL) {
			box_transition_forget(css, element, name, CSS_PSEUDO_ELEMENT_VT_OLD);
			continue;
		}
		for (which = 0; which < 2 && error == 0; which++) {
			if (which == 0 && !name->has_old)
				continue;
			if (which == 1 && !name->has_new)
				continue;
			image = box_transition_pseudo(tree, css, element, pair, pair->style,
			    which == 0 ? CSS_PSEUDO_ELEMENT_VT_OLD : CSS_PSEUDO_ELEMENT_VT_NEW, name,
			    (name->has_old && name->has_new) ? (which == 0 ? CSS_VT_FIRST : CSS_VT_LAST) : (CSS_VT_FIRST | CSS_VT_LAST),
			    image_style, &error);
			if (image == NULL)
				continue;
			if (which == 0)
				image->vt_old = name;
			else
				image->vt_new = name;

			image_own = layout_style_w(tree, image);
			if (image_own == NULL) {
				free(root_style);
				return ENOMEM;
			}

			/* The picture's shape gives the height, from the width. */
			picture_width = layout_to_px(which == 0 ? name->old_rect.width : name->new_rect.width);
			picture_height = layout_to_px(which == 0 ? name->old_rect.height : name->new_rect.height);
			if (image_own->height.unit == CSS_UNIT_AUTO && picture_width > 0.0f) {
				float width_px;

				width_px = css_length_relative(&image_own->width) ? css_length_at(&image_own->width, group_width) :
				    image_own->width.unit == CSS_UNIT_PX ? image_own->width.value : picture_width;
				image_own->height.unit = CSS_UNIT_PX;
				image_own->height.value = width_px * picture_height / picture_width;
				image_own->height.offset = 0.0f;
			}

			/* In a vertical writing mode the height is the inline size, given: the picture's shape gives the width from it. */
			if (image_own->width.unit == CSS_UNIT_AUTO && picture_height > 0.0f) {
				float height_px;

				height_px = css_length_relative(&image_own->height) ? css_length_at(&image_own->height, group_height) :
				    image_own->height.unit == CSS_UNIT_PX ? image_own->height.value : picture_height;
				image_own->width.unit = CSS_UNIT_PX;
				image_own->width.value = height_px * picture_width / picture_height;
				image_own->width.offset = 0.0f;
			}
		}
	}
	free(root_style);
	return error;
}

/* Builds the boxes of one child of a node (an element's boxes, or a text box) into a box. */
static int
box_build_child(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_node *child,
	const struct css_style *style,
	struct layout_box *box,
	int depth)
{
	const struct dom_character_data *text;
	struct layout_box *text_box;
	struct layout_box *target;
	const uint16_t *saved;
	uint16_t *units;
	const struct img_bitmap *saved_picture;
	layout_unit saved_width;
	size_t saved_length;
	int64_t started;
	int error;

	/* Elements build their own boxes; list items number themselves. */
	if (child->type == DOM_ELEMENT) {
		error = box_build_element(tree, css, (struct dom_element *)child, style, box, depth);
		if (error != 0)
			return error;
		if (box->last_child != NULL && box->last_child->node == child && box->last_child->style->display == CSS_DISPLAY_LIST_ITEM) {
			target = box_marker_target(box->last_child);
			saved_length = target->marker_length;
			saved_picture = target->marker_image;
			saved_width = target->marker_picture_width;
			saved = target->marker;
			error = box_marker(tree, box->last_child, tree->list_value);
			if (error != 0)
				return error;

			/*
			 * A box taken from the previous tree (with the list item, or alone) whose marker is another one is laid out
			 * again, with what is between it and the item, and has the fonts of its new marker picked: box_fonts_prepare
			 * reaches the children of an item the build made, and further down only when told.
			 */
			if (target->born != tree->serial &&
			    (saved_length != target->marker_length || saved != target->marker ||
			    saved_picture != target->marker_image || saved_width != target->marker_picture_width)) {
				if (box->last_child->born != tree->serial || target->parent != box->last_child)
					tree->marker_taken = 1;
				box_marker_changed(target, box->last_child);
			}
		}
		return 0;
	}

	/* Only text nodes are rendered among the others. */
	if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
		return 0;
	text = (const struct dom_character_data *)child;
	if (text->data.length == 0)
		return 0;

	/* A text box takes its element's style. */
	started = 0;
	if (tree->construct_profile)
		started = layout_profile_construct_start();
	text_box = box_new(tree, LAYOUT_TEXT, child, style, LAYOUT_WRITABLE_NO);
	if (text_box == NULL)
		return ENOMEM;

	/* The characters are copied into the tree's arena: the tree is read after a script changed the node's, until the next layout. */
	units = wb_arena_alloc(&tree->arena, text->data.length * sizeof(uint16_t));
	if (units == NULL)
		return ENOMEM;
	memcpy(units, text->data.data, text->data.length * sizeof(uint16_t));
	text_box->text = units;
	text_box->text_length = text->data.length;
	box_append(box, text_box);
	if (!tree->bidi_controls_seen)
		tree->bidi_controls_seen = box_holds_bidi_controls(units, text->data.length);
	if (tree->construct_profile)
		layout_profile_construct_add(LAYOUT_CONSTRUCT_TEXT, started);
	return 0;
}

/*
 * Builds the boxes of a node's children into a box.  An element with a shadow tree is drawn with
 * the shadow tree's children, and a slot with the nodes assigned to it (its own children when none are).
 * https://drafts.csswg.org/css-scoping/#flat-tree
 */
static int
box_build_children(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_node *node,
	const struct css_style *style,
	struct layout_box *box,
	int depth)
{
	struct dom_element *host;
	struct dom_node *child;
	int assigned;
	int error;

	/* An element with a shadow tree stands for the shadow tree's children. */
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->shadow_root != NULL) {
		for (child = ((struct dom_element *)node)->shadow_root->first_child; child != NULL; child = child->next) {
			error = box_build_child(tree, css, child, style, box, depth);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* A slot of a shadow tree stands for the nodes its host gave it. */
	if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT)) {
		host = dom_shadow_host(dom_tree_root(node));
		if (host != NULL) {
			tree->slotted_content = 1;
			assigned = 0;
			for (child = dom_slot_next_assigned((struct dom_element *)node, NULL); child != NULL;
			    child = dom_slot_next_assigned((struct dom_element *)node, child)) {
				assigned = 1;
				error = box_build_child(tree, css, child, style, box, depth);
				if (error != 0)
					return error;
			}
			if (assigned)
				return 0;
		}
	}

	/* Each child: an element's boxes, or a text box. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = box_build_child(tree, css, child, style, box, depth);
		if (error != 0)
			return error;
	}

	/* Succeeded: the children are built. */
	return 0;
}

/*
 * Finds the pictures of the masks a box's style names by URL, one for each layer.  A <mask> element of the document is a
 * picture of the table's that is drawn at the size the box is painted at; any other URL names an image of its own.  A box
 * with a layer that is such an element, or no picture, is listed in its tree: the element may come, go or change.
 */
static int
box_find_mask(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct css_mask_layer layer;
	struct layout_mask_box *listed;
	const struct img_bitmap *picture;
	int layers;
	int index;
	int wanted;

	/* A mask of several layers keeps a picture for each. */
	layers = css_mask_layer_count(box->style);
	if (layers > 1) {
		box->mask_layers = wb_arena_zalloc(&tree->arena, (size_t)layers * sizeof(*box->mask_layers));
		if (box->mask_layers == NULL)
			return ENOMEM;
	}

	/* Each layer that names a URL finds its picture. */
	wanted = 0;
	for (index = 0; index < layers; index++) {
		css_mask_layer(box->style, index, &layer);
		if (layer.base.image == NULL)
			continue;
		picture = box_find_mask_picture(tree, box, index, layer.base.image);
		if (index == 0)
			box->mask = picture;
		if (box->mask_layers != NULL)
			box->mask_layers[index] = picture;

		/* A <mask> element, or a picture not there yet, may change with the document's elements. */
		if (picture == NULL || (box->mask_elements & (1U << index)) != 0U)
			wanted = 1;
	}

	/* Succeeded: pictures of the URLs' own stand whatever becomes of the document's elements. */
	if (!wanted)
		return 0;

	/* The box is listed after the ones the tree has. */
	listed = wb_arena_alloc(&tree->arena, sizeof(*listed));
	if (listed == NULL)
		return ENOMEM;
	listed->next = NULL;
	listed->box = box;
	if (tree->mask_last != NULL)
		tree->mask_last->next = listed;
	else
		tree->mask_first = listed;
	tree->mask_last = listed;

	/* Succeeded: the box is listed. */
	return 0;
}

/*
 * Finds the picture of the URL of one layer of a box's mask: the record of a <mask> element of the document (the layer's
 * bit of mask_elements is then set), else the picture of an image of its own; NULL while there is neither.
 */
static const struct img_bitmap *
box_find_mask_picture(
	struct layout_tree *tree,
	struct layout_box *box,
	int index,
	const struct vm_string *url)
{
	const struct dom_element *mask;
	const struct img_bitmap *picture;
	float unused_density;

	/* Looks the URL up as a <mask> element of the document, when the table can draw one. */
	if (tree->image_lookup != NULL && tree->css != NULL && tree->document != NULL) {
		mask = layout_mask_element((struct dom_document *)tree->document, url);
		if (mask != NULL) {
			picture = tree->image_lookup(tree->image_context, tree->css, mask, box->style, index, &unused_density);
			if (picture != NULL) {
				box->mask_elements = (unsigned char)(box->mask_elements | (1U << index));
				return picture;
			}
		}
	}

	/* Otherwise the URL is an image's (an .svg or a .png of its own), when the page can load one. */
	if (tree->url_lookup == NULL)
		return NULL;
	picture = tree->url_lookup(tree->image_context, tree->document, url);

	/* Succeeded: the image, NULL while there is none. */
	return picture;
}

/*
 * Combines what a box and the boxes below it hold for the walks after the
 * layout.  Below it, it goes into the boxes this tree (serial) made or laid
 * out and the ones not known, and every box when every is set; a box taken as
 * it was keeps its bits.
 */
static void
box_within_combine(
	struct css_engine *css,
	struct layout_box *box,
	uint64_t serial,
	int every)
{
	struct layout_box *child;
	unsigned within;

	/* What the box itself holds, then what is below it. */
	within = box_within_own(css, box);
	for (child = box->first_child; child != NULL; child = child->next) {
		if (every || child->born == serial || (child->within & LAYOUT_WITHIN_UNKNOWN) != 0U)
			box_within_combine(css, child, serial, every);
		within |= child->within;
	}
	box->within = (unsigned char)within;
}

/* What a box by itself holds for the walks after the layout (LAYOUT_WITHIN_*). */
static unsigned
box_within_own(
	struct css_engine *css,
	const struct layout_box *box)
{
	const struct dom_element *element;
	const struct dom_node *up;
	const struct css_style *kept;
	unsigned within;
	int animates;
	int far;

	/* A style of the box's own with an animation or a transition (a ::before's and an ::after's boxes have no node). */
	within = 0U;
	if (box->style != NULL) {
		animates = css_style_animates(box->style);
		if (animates || box->style->transition_duration != NULL)
			within |= LAYOUT_WITHIN_MOTION;
	}

	/* What it paints by itself, apart from what is in it. */
	far = layout_box_paints_far(box);
	if (far)
		within |= LAYOUT_WITHIN_FAR;
	if (box->node == NULL)
		return within;

	/* An element's box: a transition record, an inline svg, a query container, an embedded document. */
	if (box->node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)box->node;
		if (element->transition_count != 0U || (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG))
			within |= LAYOUT_WITHIN_MOTION;
		if (box->style != NULL && box->style->container_type != CSS_CONTAINER_NORMAL)
			within |= LAYOUT_WITHIN_CONTAINER;
		if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_IFRAME || element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED))
			within |= LAYOUT_WITHIN_FRAME;
	}

	/*
	 * A node whose parent element is of display: contents, which the walks report with it.  A parent that has the box's
	 * parent box is not, but for the root element, which keeps a box of its own.
	 */
	up = box->node->parent;
	if (up == NULL || up->type != DOM_ELEMENT)
		return within;
	if (box->parent != NULL && box->parent->node == up && up->parent != NULL && up->parent->type == DOM_ELEMENT)
		return within;
	kept = css_engine_kept_style(css, (const struct dom_element *)up);
	if (kept == NULL || kept->display == CSS_DISPLAY_CONTENTS)
		within |= LAYOUT_WITHIN_CONTENTS;
	return within;
}

/*
 * Tells whether a replaced box shows nothing but a still picture that its clip keeps inside it: an <img> or an inline svg.
 * The page looks for its canvases, its videos and its documents in its list, and takes an image the list leaves out for one
 * far from the viewport.
 */
static int
box_picture_still(
	const struct layout_box *box)
{
	const struct dom_element *element;
	const struct css_style *style;
	int picture;

	/* Only an element's box with no boxes of its own inside. */
	if (box->node == NULL || !box->node_element || box->first_child != NULL)
		return 0;

	/* Only an <img> or an inline svg. */
	element = (const struct dom_element *)box->node;
	picture = 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG)
		picture = 1;
	else if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG)
		picture = 1;
	if (!picture)
		return 0;

	/* A picture that is not cut on both axes may pass its box, as one with a clip margin may. */
	style = box->style;
	if (style->overflow_x == CSS_OVERFLOW_VISIBLE || style->overflow_y == CSS_OVERFLOW_VISIBLE)
		return 0;
	if (style->clip_margin != 0.0f)
		return 0;

	/* Succeeded: the picture stays in the box. */
	return 1;
}

/*
 * Tells whether what a box paints by itself may reach far out of its box and its lines (a shadow, an outline, a border
 * image, a decoration moved away from its text, glyphs larger than LAYOUT_NEAR_FONT, columns, a picture not cut to its
 * box, or content that its containment leaves out of what it covers), or shows a background picture, a control or a
 * document, which the page looks for in its list.
 */
int
layout_box_paints_far(
	const struct layout_box *box)
{
	const struct css_style *style;
	unsigned contained;
	int pictured;
	int still;

	/* A box the columns of a multicol container cut, and the container: what they cover is not where it is painted. */
	if (box->fragmented || box->continuation || box->multicol_used != 0)
		return 1;

	/* A control, and the images of a view transition. */
	if (box->control != DOM_CONTROL_NONE ||
	    box->vt_old != NULL ||
	    box->vt_new != NULL)
		return 1;

	/* A replaced box that may show more than a still picture inside it. */
	if (box->kind == LAYOUT_REPLACED || box->replaced) {
		still = box_picture_still(box);
		if (!still)
			return 1;
	}

	/* A box of no style paints nothing. */
	style = box->style;
	if (style == NULL)
		return 0;

	/* What is drawn past the box's edges. */
	if (style->shadow_count != 0 ||
	    style->text_shadow_count != 0 ||
	    style->border_image != NULL)
		return 1;

	/* An outline (the style of an anonymous block keeps the initial width, with no outline to draw). */
	if (style->outline_style != CSS_BORDER_NONE && style->outline_width > 0.0f)
		return 1;

	/* What its text draws past its lines. */
	if (style->text_underline_offset.unit != CSS_UNIT_AUTO ||
	    style->font_size > LAYOUT_NEAR_FONT ||
	    style->text_stroke_width > LAYOUT_NEAR_FONT)
		return 1;

	/* Overflow that containment keeps out of what the boxes around it cover. */
	contained = layout_containment(box);
	if (contained != 0U)
		return 1;

	/* Background pictures. */
	pictured = layout_box_has_background(box);
	if (pictured)
		return 1;

	/* Nothing of it is far, or a picture. */
	return 0;
}

/* Hashes the bytes of a style, a word at a time. */
static uint64_t
box_style_hash(
	const struct css_style *style)
{
	const unsigned char *bytes;
	uint64_t hash;
	uint64_t word;
	size_t index;

	/* Each whole word; bytes past the last one only make a collision, which the comparison of the styles tells apart. */
	bytes = (const unsigned char *)style;
	hash = 0xcbf29ce484222325ULL;
	for (index = 0; index + sizeof(word) <= sizeof(*style); index += sizeof(word)) {
		memcpy(&word, bytes + index, sizeof(word));
		hash = (hash ^ word) * 0x9e3779b97f4a7c15ULL;
		hash ^= hash >> 32;
	}

	/* Succeeded: the hash. */
	return hash;
}

/* Finds, among the styles that boxes of a tree share, the one of the same bytes as a style; NULL for none. */
static const struct css_style *
box_shared_style(
	const struct layout_tree *tree,
	const struct css_style *style)
{
	const struct css_style *held;
	uint64_t hash;
	size_t slot;
	int differs;

	/* None is shared yet. */
	if (tree->shared_styles == NULL)
		return NULL;

	/* From the slot of the hash to a free one. */
	hash = box_style_hash(style);
	slot = (size_t)hash & (tree->shared_style_room - 1U);
	for (held = tree->shared_styles[slot]; held != NULL; held = tree->shared_styles[slot]) {
		differs = memcmp(held, style, sizeof(*style));
		if (differs == 0)
			return held;
		slot = (slot + 1U) & (tree->shared_style_room - 1U);
	}

	/* No style has these bytes. */
	return NULL;
}

/*
 * Adds a style to those that boxes of a tree share.  The style is in the
 * tree's arena and is not written any more.  Without memory for a larger
 * table it is left out: the boxes after it then get copies of their own.
 */
static void
box_share_style(
	struct layout_tree *tree,
	const struct css_style *style)
{
	const struct css_style **slots;
	uint64_t hash;
	size_t room;
	size_t index;
	size_t slot;

	/* A table of four times the slots, when this one would be more than half full (the old one stays in the arena). */
	if ((tree->shared_style_count + 1U) * 2U > tree->shared_style_room) {
		room = tree->shared_style_room * 4U;
		if (room == 0U)
			room = BOX_SHARED_STYLES_MIN;
		slots = wb_arena_zalloc(&tree->arena, room * sizeof(*slots));
		if (slots == NULL)
			return;

		/* The styles held move to it. */
		for (index = 0; index < tree->shared_style_room; index++) {
			if (tree->shared_styles[index] == NULL)
				continue;
			hash = box_style_hash(tree->shared_styles[index]);
			slot = (size_t)hash & (room - 1U);
			while (slots[slot] != NULL)
				slot = (slot + 1U) & (room - 1U);
			slots[slot] = tree->shared_styles[index];
		}
		tree->shared_styles = slots;
		tree->shared_style_room = room;
	}

	/* The style, in the first free slot from its hash. */
	hash = box_style_hash(style);
	slot = (size_t)hash & (tree->shared_style_room - 1U);
	while (tree->shared_styles[slot] != NULL)
		slot = (slot + 1U) & (tree->shared_style_room - 1U);
	tree->shared_styles[slot] = style;
	tree->shared_style_count++;
}

/* Gives a box a copy of its style of its own (layout.h). */
struct css_style *
layout_style_own(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct css_style *own;

	/* A box that has one keeps it. */
	if (box->own_style != NULL)
		return box->own_style;

	/* A copy of the style it shares. */
	own = wb_arena_alloc(&tree->arena, sizeof(*own));
	if (own == NULL)
		return NULL;
	*own = *box->style;
	box->own_style = own;
	box->style = own;
	wb_stats_add(WB_STAT_LAYOUT_STYLES_OWNED_COUNT, 1);

	/* Succeeded: the copy. */
	return own;
}

/* Allocates a box in the tree's arena, noting whether the layout writes its style (LAYOUT_WRITABLE_NO or _YES). */
static struct layout_box *
box_new(
	struct layout_tree *tree,
	int kind,
	struct dom_node *node,
	const struct css_style *style,
	int writable)
{
	struct layout_box *box;
	struct css_style *own;
	const struct css_style *shared;
	int anchored;
	int differs;
	int wants;
	int error;

	/* Allocates it zeroed. */
	box = wb_arena_zalloc(&tree->arena, sizeof(*box));
	if (box == NULL)
		return NULL;

	/* Records its kind and node, and whether the layout writes its style. */
	box->kind = kind;
	box->node = node;
	box->node_element = (unsigned char)(node != NULL && node->type == DOM_ELEMENT);
	box->writable = (unsigned char)writable;

	/* Its style: the one boxes share when the layout does not write it and one of these bytes is there, or a copy of its own. */
	shared = NULL;
	if (writable == LAYOUT_WRITABLE_NO)
		shared = box_shared_style(tree, style);
	own = NULL;
	if (shared == NULL) {
		own = wb_arena_alloc(&tree->arena, sizeof(*own));
		if (own == NULL)
			return NULL;
		*own = *style;
		shared = own;
	}
	box->own_style = own;
	box->style = shared;

	/* When it was made, and what is not known of it yet. */
	box->born = tree->serial;
	box->within = LAYOUT_WITHIN_UNKNOWN;
	if (style->width.unit == CSS_UNIT_AUTO || style->width.unit == CSS_UNIT_MIN_CONTENT || style->width.unit == CSS_UNIT_MAX_CONTENT)
		box->table_auto = 1;
	if (style->offset_path != NULL) {
		box->motion = wb_arena_zalloc(&tree->arena, sizeof(*box->motion));
		if (box->motion == NULL)
			return NULL;
		box->motion->view_width = layout_to_px(tree->viewport_width);
		box->motion->view_height = layout_to_px(tree->viewport_height);
	}
	if (style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		tree->vertical_seen = 1;
	if (kind == LAYOUT_TEXT && style->text_transform != CSS_TEXT_TRANSFORM_NONE)
		tree->transform_seen = 1;

	/*
	 * A grid container, and a box whose style points at shared tracks, has copies of them of its own: the layout
	 * writes a container's, and no box of the tree points at a value the engine may free.
	 */
	wants = box_wants_own_tracks(style);
	if (wants) {
		error = box_own_rooms(tree, box, own);
		if (error != 0)
			return NULL;
	}

	/* The filters, backdrop filters and box shadows of a copy are the tree's own copies too (a shared style has none). */
	if (own != NULL) {
		error = box_own_effects(tree, own);
		if (error != 0)
			return NULL;
	}

	/* A box with anchor functions has them finished in its style: one the layout writes, whatever it is. */
	anchored = layout_anchor_wanted(box);
	if (anchored)
		box->writable = LAYOUT_WRITABLE_YES;

	/* Anchor functions are only for boxes out of the flow; the others' are invalid. */
	if (box->style->position != CSS_POSITION_ABSOLUTE && box->style->position != CSS_POSITION_FIXED && anchored) {
		error = layout_anchor_resolve(tree, box, 0, 0, 0, 0);
		if (error != 0)
			return NULL;
	}

	/*
	 * A copy the layout does not write, and in which nothing was replaced by what is this box's alone (its bytes are still
	 * those of the style it was made from), is shared with the boxes of that style made after this one.
	 */
	if (own != NULL && !wants && box->writable == LAYOUT_WRITABLE_NO) {
		differs = memcmp(own, style, sizeof(*own));
		if (differs == 0) {
			box_share_style(tree, own);
			box->own_style = NULL;
		}
	}

	/* An element's box finds the background image its style names (text shares its element's style, not its box). */
	if (kind != LAYOUT_TEXT && style->background_image != NULL && tree->url_lookup != NULL)
		box->background = tree->url_lookup(tree->image_context, tree->document, style->background_image);

	/* An element's box finds the masks its style names: <mask> elements of the document, or pictures. */
	if (kind != LAYOUT_TEXT && (style->mask_image != NULL || style->mask_more != NULL)) {
		error = box_find_mask(tree, box);
		if (error != 0)
			return NULL;
	}

	/* An element's box finds the border image its style names. */
	if (kind != LAYOUT_TEXT && style->border_image != NULL && style->border_image->image != NULL && tree->url_lookup != NULL)
		box->border_image = tree->url_lookup(tree->image_context, tree->document, style->border_image->image);

	/* A background with several layers: each layer after the first finds its own image. */
	if (kind != LAYOUT_TEXT && css_background_layer_count(style) > 1) {
		error = box_find_layer_images(tree, box);
		if (error != 0)
			return NULL;
	}

	/* What the box is, counted. */
	wb_stats_add(WB_STAT_LAYOUT_BOXES_MADE_COUNT, 1);
	if (box->own_style != NULL)
		wb_stats_add(WB_STAT_LAYOUT_STYLES_OWNED_COUNT, 1);
	if (kind == LAYOUT_TEXT)
		wb_stats_add(WB_STAT_LAYOUT_BOXES_TEXT_COUNT, 1);
	if (box->writable == LAYOUT_WRITABLE_YES)
		wb_stats_add(WB_STAT_LAYOUT_BOXES_WRITABLE_COUNT, 1);

	/* Succeeded: the box is detached. */
	return box;
}

/* Gives a box's own copy of its style copies of its filters, backdrop filters, box shadows, clip-path and shape-outside shapes, background and mask lists, offset-path and generated content in the tree's arena (the engine may sweep these shared values while it lives; what else the style points at stays in the engine, which the tree's owner keeps as long as the tree).  Returns 0 or ENOMEM. */
static int
box_own_effects(
	struct layout_tree *tree,
	struct css_style *style)
{
	struct css_filter *filters;
	struct css_transform_op *ops;
	struct css_shadow *shadows;
	struct css_background_more *layers;
	struct css_mask_more *masks;
	struct css_content *content;
	struct css_content_item *items;
	struct css_offset_path *path;
	char *data;
	size_t length;

	/* The filters. */
	if (style->filters != NULL && style->filter_count > 0) {
		filters = wb_arena_alloc(&tree->arena, (size_t)style->filter_count * sizeof(*filters));
		if (filters == NULL)
			return ENOMEM;
		memcpy(filters, style->filters, (size_t)style->filter_count * sizeof(*filters));
		style->filters = filters;
	}

	/* The backdrop filters. */
	if (style->backdrop_filters != NULL && style->backdrop_filter_count > 0) {
		filters = wb_arena_alloc(&tree->arena, (size_t)style->backdrop_filter_count * sizeof(*filters));
		if (filters == NULL)
			return ENOMEM;
		memcpy(filters, style->backdrop_filters, (size_t)style->backdrop_filter_count * sizeof(*filters));
		style->backdrop_filters = filters;
	}

	/* The functions of transform. */
	if (style->transform_ops != NULL && style->transform_op_count > 0) {
		ops = wb_arena_alloc(&tree->arena, (size_t)style->transform_op_count * sizeof(*ops));
		if (ops == NULL)
			return ENOMEM;
		memcpy(ops, style->transform_ops, (size_t)style->transform_op_count * sizeof(*ops));
		style->transform_ops = ops;
	}

	/* The box shadows. */
	if (style->shadows != NULL && style->shadow_count > 0) {
		shadows = wb_arena_alloc(&tree->arena, (size_t)style->shadow_count * sizeof(*shadows));
		if (shadows == NULL)
			return ENOMEM;
		memcpy(shadows, style->shadows, (size_t)style->shadow_count * sizeof(*shadows));
		style->shadows = shadows;
	}

	/* The lists of the background's layers (an animation's are shared values). */
	if (style->background_more != NULL) {
		layers = wb_arena_alloc(&tree->arena, sizeof(*layers));
		if (layers == NULL)
			return ENOMEM;
		memcpy(layers, style->background_more, sizeof(*layers));
		style->background_more = layers;
	}

	/* The lists of the mask's layers. */
	if (style->mask_more != NULL) {
		masks = wb_arena_alloc(&tree->arena, sizeof(*masks));
		if (masks == NULL)
			return ENOMEM;
		memcpy(masks, style->mask_more, sizeof(*masks));
		style->mask_more = masks;
	}

	/* The shapes of clip-path and shape-outside (a transition's are shared values). */
	if (box_own_shape(tree, &style->clip_shape) != 0 || box_own_shape(tree, &style->shape_outside) != 0)
		return ENOMEM;

	/* The offset-path, with the text of its path(); its shape and url() stay in the engine. */
	if (style->offset_path != NULL) {
		path = wb_arena_alloc(&tree->arena, sizeof(*path));
		if (path == NULL)
			return ENOMEM;
		*path = *style->offset_path;

		/* The text of a path() goes with it. */
		if (path->kind == CSS_OFFSET_PATH_DATA && path->data != NULL) {
			length = strlen(path->data) + 1U;
			data = wb_arena_alloc(&tree->arena, length);
			if (data == NULL)
				return ENOMEM;
			memcpy(data, path->data, length);
			path->data = data;
		}
		style->offset_path = path;
	}

	/* The generated content, which a paint patch reads again for the picture of an element's url() (its strings are atoms). */
	if (style->content != NULL) {
		content = wb_arena_alloc(&tree->arena, sizeof(*content));
		if (content == NULL)
			return ENOMEM;
		content->count = style->content->count;
		content->items = NULL;

		/* The items, when there are any. */
		if (content->count > 0) {
			items = wb_arena_alloc(&tree->arena, content->count * sizeof(*items));
			if (items == NULL)
				return ENOMEM;
			memcpy(items, style->content->items, content->count * sizeof(*items));
			content->items = items;
		}
		style->content = content;
	}

	/* Succeeded: the box points at none of the values the engine may sweep. */
	return 0;
}

/* Makes a shape a box's style points at one of the tree's arena, with its points, commands and path() text.  Returns 0 or ENOMEM. */
static int
box_own_shape(
	struct layout_tree *tree,
	const struct css_shape **shape)
{
	struct css_length (*points)[2];
	struct css_shape_command *commands;
	struct css_shape *copy;
	char *data;
	size_t length;

	/* none is nothing to copy. */
	if (*shape == NULL)
		return 0;
	copy = wb_arena_alloc(&tree->arena, sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, *shape, sizeof(*copy));

	/* The vertices of polygon(). */
	if (copy->point_count != 0U) {
		points = wb_arena_alloc(&tree->arena, (size_t)copy->point_count * sizeof(*points));
		if (points == NULL)
			return ENOMEM;
		memcpy(points, copy->points, (size_t)copy->point_count * sizeof(*points));
		copy->points = (const struct css_length (*)[2])points;
	}

	/* The commands of shape(). */
	if (copy->command_count != 0U) {
		commands = wb_arena_alloc(&tree->arena, (size_t)copy->command_count * sizeof(*commands));
		if (commands == NULL)
			return ENOMEM;
		memcpy(commands, copy->commands, (size_t)copy->command_count * sizeof(*commands));
		copy->commands = commands;
	}

	/* The text of path(). */
	if (copy->path_data != NULL) {
		length = strlen(copy->path_data) + 1U;
		data = wb_arena_alloc(&tree->arena, length);
		if (data == NULL)
			return ENOMEM;
		memcpy(data, copy->path_data, length);
		copy->path_data = data;
	}

	/* Succeeded: the box points at its own shape. */
	*shape = copy;
	return 0;
}

/*
 * Tells whether a box of an element can take the values a new style of the
 * element has of what is painted of the box, and its transform
 * (layout_box_patch_paint), and stay what a layout would make of it: the
 * element's one box, or its ::before's or ::after's with their new style (not
 * cut around blocks, not a part of one cut, nor a later fragment, nor another
 * pseudo-element's or a view transition's), as the
 * layout left it (its style the physical one, and no position-try fallback's
 * base kept for the next pass), whose new opacity neither makes nor ends a
 * stacking context, and which can be moved to where its new transform puts
 * it (box_transform_patchable).
 */
int
layout_box_paint_patchable(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct css_style *from)
{
	struct css_style style;

	/* The box of a foreignObject is placed and transformed by its svg's layout, not by its element's style. */
	if (box->svg_fo != NULL)
		return 0;

	/* The element's one box, or its ::before's or ::after's, standing as the layout left it (not the plain one of display: contents). */
	if (box->pseudo != 0 && box->pseudo != CSS_PSEUDO_ELEMENT_BEFORE && box->pseudo != CSS_PSEUDO_ELEMENT_AFTER)
		return 0;
	if (box->pseudo != 0 && from->display == CSS_DISPLAY_CONTENTS)
		return 0;
	if (box->continuation || box->fragmented || box->vt_tree || box->physical_style != NULL || box->try_base != NULL)
		return 0;
	if (box->split_of != NULL || box->split_style != NULL || box->split_lead != NULL || box->split_tail != NULL || box->split_part != 0)
		return 0;

	/*
	 * With the new opacity, the box makes a stacking context when it made one before (its other values are the layout's,
	 * which the element's style alone does not tell), by what applies to the box: an inline box's transform does not
	 * unless it is positioned.
	 */
	memcpy(&style, box->style, sizeof(style));
	style.opacity = from->opacity;
	if (box_makes_context(box, &style) != layout_makes_context(box))
		return 0;

	/* A new transform. */
	if (layout_box_transform_differs(box, from) && !box_transform_patchable(tree, box, from))
		return 0;
	return 1;
}

/* Tells whether a box's transform is not the one a style of its element has (a text box is not transformed: its own is not looked at). */
int
layout_box_transform_differs(
	const struct layout_box *box,
	const struct css_style *from)
{
	if (box->kind == LAYOUT_TEXT)
		return 0;
	return !css_style_transform_same(box->style, from);
}

/*
 * Tells whether a box can be moved and scaled to where a new transform puts
 * it, as the final pass of a layout would (box_transform_place), without
 * anything else of the tree changing: a block with a transform before and
 * after (so it contains the boxes out of the flow inside it, and makes a
 * stacking context either way), not the root, nor an atomic piece of a
 * line (a replaced block with no box inside only where the new transform
 * leaves it at its place and size), whose transform scales, turns or skews when it did if
 * something is inside it (whether the boxes inside it are painted in their
 * own turns depends on that), that is not a sticky box (whose pin is made of
 * where it and its containing block stand), nor placed by an anchor or in a
 * tree any anchor places a box in.  A box in a sticky one, or in a fixed one
 * that the viewport holds, or that is the fixed one, can take it: that pin is
 * made of the holding box and what is around it, and moves the box by as far
 * as it moves the holding box.  A scrolled container that holds it holds its scroll within what
 * the boxes inside it cover, so the new transform must move the box as far down as the old one
 * did there (one that turns or scales it, or moves it across).
 * Inside it is nothing that is placed apart from it (box_transform_contained),
 * but the boxes out of the flow that it contains when the new transform does
 * not move what is inside it (one that only turns it).
 * A box whose content moves has its content box where the final pass put it
 * (the content moves by what that moves; a scroll or a pin moved that place
 * with the box).  A replaced box is taken only when its new transform leaves
 * it where it stands.  A box out of the flow does not cross the side the
 * document scrolls from and does not make the document taller with the new
 * transform, and when the document is as tall as it reaches, it reaches as far
 * with the new transform (one that moves it across, or turns it, leaves the
 * document as tall).  One that stays before that side is held so against the
 * lowest bottom of the boxes there.
 */
static int
box_transform_patchable(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct css_style *from)
{
	struct css_style style;
	struct css_matrix matrix;
	struct layout_box moved;
	const struct layout_box *up;
	double scroll_x;
	double scroll_y;
	layout_unit reach;
	layout_unit dx;
	layout_unit dy;
	layout_unit old_x;
	layout_unit old_y;
	layout_unit new_x;
	layout_unit new_y;
	layout_unit height;
	int scrolled;
	int turns;
	int turned;
	int held;
	int before;
	int moved_before;
	int in_3d;
	int preserves;

	/* A box with an offset-path before or after requires a full layout pass. */
	if (box->style->offset_path != NULL || from->offset_path != NULL)
		return 0;

	/* A block with a transform before and after, not the root, nor a piece of a line; an element's, or a ::before's or ::after's. */
	if (box->kind != LAYOUT_BLOCK || box->atomic || box->parent == NULL)
		return 0;
	if (box->replaced && box->first_child != NULL)
		return 0;
	if (box->pseudo == 0 && (box->node == NULL || !box->node_element))
		return 0;
	if (!(box->style->transform_set || box->style->transform_own != 0) || !(from->transform_set || from->transform_own != 0))
		return 0;

	/* In a 3D rendering context the maps of the planes and their order of depth go through the transform. */
	in_3d = layout_box_in_3d(box);
	if (in_3d)
		return 0;
	preserves = css_style_preserves_3d(box->style);
	if (preserves)
		return 0;
	preserves = css_style_preserves_3d(from);
	if (preserves)
		return 0;

	/* A box with something inside keeps whether its transform has a linear part, which decides how that is painted. */
	if (box->first_child != NULL || box->lines != NULL) {
		turns = box_linear_part(box, box->style, &matrix);
		turned = box_linear_part(NULL, from, &matrix);
		if (turns != turned)
			return 0;
	}

	/*
	 * Not placed by an anchor, nor a sticky box itself (a box that holds it, sticky or a fixed one in the viewport, moves it
	 * by its pin alone); whether a scrolled container holds it.
	 */
	if (box->anchored || box->anchor_box != NULL)
		return 0;
	if (box->style->position == CSS_POSITION_STICKY)
		return 0;
	scrolled = 0;
	for (up = box; up != NULL; up = up->parent) {
		if (up->pin != 0 && !layout_fixed_to_viewport(up) && (up == box || up->style->position != CSS_POSITION_STICKY))
			return 0;
		if (up != box && layout_scroll_offset(up, &scroll_x, &scroll_y))
			scrolled = 1;
	}

	/*
	 * In a scrolled container, which holds its scroll within what it covers, the box reaches as far down before a scale with
	 * the new transform, or what is between it and the container holds it where it was and where it goes.
	 */
	if (scrolled) {
		box_transform_translation(box, box->style, &old_x, &old_y);
		box_transform_translation(box, from, &new_x, &new_y);
		turns = box_linear_part(box, box->style, &matrix);
		turned = box_linear_part(NULL, from, &matrix);
		held = new_y == old_y || box_transform_held(box, new_x - old_x, new_y - old_y, turns || turned);
		if (!held)
			return 0;
	}

	/* Where the new transform puts it: a box with something inside moves what is inside by dx, dy. */
	memcpy(&style, box->style, sizeof(style));
	box_transform_take(&style, from, NULL);
	memcpy(&moved, box, sizeof(moved));
	moved.style = &style;
	box_transform_place(&moved, &dx, &dy);
	moved.x += dx;
	moved.y += dy;

	/* A replaced box (an svg's picture drawn as a block) is taken only where it stands: one the transform only turns or scales. */
	if (box->replaced && (dx != 0 || dy != 0))
		return 0;

	/* Nothing inside placed apart from it (the boxes out of the flow it contains stay where they are when nothing inside moves). */
	if (!box_transform_contained(box, dx == 0 && dy == 0, 0))
		return 0;

	/* Its content box where the final pass put it. */
	if ((dx != 0 || dy != 0) && (box->abs_x != box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] ||
	    box->abs_y != box->y + box->border[CSS_TOP] + box->padding[CSS_TOP]))
		return 0;

	/*
	 * A box out of the flow that would make the document taller, or that the document is as tall as (as it was placed or as
	 * it stands) and that would reach elsewhere: the document's height would be another.
	 */
	if (box->out_of_flow && !layout_fixed_to_viewport(box)) {
		/* One moved across the side the document scrolls from starts or stops making it taller. */
		before = layout_before_scroll_start(tree, box);
		moved_before = layout_before_scroll_start(tree, &moved);
		if (before != moved_before)
			return 0;

		/* One that stays before it is held against what was remembered of the boxes left out. */
		height = tree->document_base;
		if (before)
			height = tree->before_start_bottom;
		reach = box_transform_reach(box);
		if (box_transform_reach(&moved) > height)
			return 0;
		if (reach >= height && box_transform_reach(&moved) != reach)
			return 0;
	}
	return 1;
}

/*
 * Tells whether a box that its new transform moves by dx and dy leaves what the scrolled container around it scrolls over as it is:
 * a box below the container cuts what is outside it, or covers the box and what is inside it in both places (not told of one that
 * is turned or scaled before or after, nor past a box that is).  A box out of the flow is cut and covered from its containing block up.
 */
static int
box_transform_held(
	const struct layout_box *box,
	layout_unit dx,
	layout_unit dy,
	int turned)
{
	struct layout_paint_map map;
	const struct layout_box *from;
	const struct layout_box *up;
	layout_unit bounds[4];
	layout_unit right;
	layout_unit bottom;
	double scroll_x;
	double scroll_y;
	int cuts;

	/* Both places. */
	layout_scroll_cover(box, bounds);
	bounds[0] += dx < 0 ? dx : 0;
	bounds[1] += dy < 0 ? dy : 0;
	bounds[2] += dx > 0 ? dx : 0;
	bounds[3] += dy > 0 ? dy : 0;

	/* Each box around it below the container that has an area. */
	from = box->out_of_flow ? layout_containing_box(box) : box->parent;
	for (up = from; up != NULL && !layout_scroll_offset(up, &scroll_x, &scroll_y); up = up->parent) {
		if (up->kind != LAYOUT_BLOCK && up->kind != LAYOUT_ANONYMOUS_BLOCK)
			continue;
		right = up->x + up->border[CSS_LEFT] + up->padding[CSS_LEFT] + up->width + up->padding[CSS_RIGHT] + up->border[CSS_RIGHT];
		bottom = up->y + up->border[CSS_TOP] + up->padding[CSS_TOP] + up->height + up->padding[CSS_BOTTOM] + up->border[CSS_BOTTOM];
		if (right <= up->x || bottom <= up->y) {
			turned |= layout_paint_map_own(up, &map);
			continue;
		}

		/* It cuts both ways. */
		cuts = up->style->overflow_y != CSS_OVERFLOW_VISIBLE && up->style->overflow_y != CSS_OVERFLOW_CLIP && layout_clips(up);
		if (cuts)
			return 1;

		/* It covers both places. */
		if (!turned && bounds[0] >= up->x && bounds[1] >= up->y && bounds[2] <= right && bounds[3] <= bottom)
			return 1;
		turned |= layout_paint_map_own(up, &map);
	}
	return 0;
}

/* Tells how far down a box out of the flow makes the document reach: the bottom of its margin box where it stands (its translation moved it there, its scale is painted). */
static layout_unit
box_transform_reach(
	const struct layout_box *box)
{
	return box->y + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM] +
	    box->margin[CSS_BOTTOM];
}

/* Tells how far the translation of the transform of style would move a box from where the layout placed it. */
static void
box_transform_translation(
	const struct layout_box *box,
	const struct css_style *style,
	layout_unit *dx,
	layout_unit *dy)
{
	struct layout_box base;

	memcpy(&base, box, sizeof(base));
	base.style = style;
	*dx = 0;
	*dy = 0;
	box_transform_offset(&base, base.x, base.y, dx, dy);
}

/*
 * Tells whether nothing below a box is placed apart from it, so that all
 * of it moves with it: no box out of the flow (placed in its containing
 * block's pass, and making the document taller), unless still says that
 * nothing inside moves (a transformed box contains them, so they stay where
 * its pass placed them), nor a sticky, pinned or anchored box, nor one cut
 * into fragments or columns, of the view transition, or with a position-try
 * fallback; a tree deeper than the layout builds to says no.
 */
static int
box_transform_contained(
	const struct layout_box *box,
	int still,
	int depth)
{
	const struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if ((child->out_of_flow && !still) || child->pin != 0 || child->style->position == CSS_POSITION_STICKY || child->anchored || child->anchor_box != NULL)
			return 0;
		if (child->fragmented || child->continuation || child->vt_tree || child->try_base != NULL || child->physical_style != NULL)
			return 0;
		if (!box_transform_contained(child, still, depth + 1))
			return 0;
	}
	return 1;
}

/*
 * Finds how far a new transform of a block's style moves the block and what
 * is inside it from where they stand (moved_x, moved_y): by what its
 * translation moved, as the final pass of a layout would place them; the
 * linear part is painted.  transform_dx and _dy are the new ones.
 */
static void
box_transform_place(
	struct layout_box *box,
	layout_unit *moved_x,
	layout_unit *moved_y)
{
	layout_unit dx;
	layout_unit dy;

	dx = 0;
	dy = 0;
	box_transform_offset(box, box->x, box->y, &dx, &dy);
	*moved_x = dx - box->transform_dx;
	*moved_y = dy - box->transform_dy;
	box->transform_dx = dx;
	box->transform_dy = dy;
}

/*
 * Gives a style the transform of another: its functions (written in ops,
 * room for them, unless ops is NULL: the other's are pointed at), its
 * origin, its transform-box and the individual transform properties.
 */
static void
box_transform_take(
	struct css_style *style,
	const struct css_style *from,
	struct css_transform_op *ops)
{
	/* The functions. */
	if (from->transform_ops == NULL || from->transform_op_count <= 0) {
		style->transform_ops = NULL;
		style->transform_op_count = 0;
	} else if (ops == NULL) {
		style->transform_ops = from->transform_ops;
		style->transform_op_count = from->transform_op_count;
	} else {
		memcpy(ops, from->transform_ops, (size_t)from->transform_op_count * sizeof(*ops));
		style->transform_ops = ops;
		style->transform_op_count = from->transform_op_count;
	}

	/* The reference box, the origin and the individual properties. */
	style->transform_box = from->transform_box;
	memcpy(style->transform_origin, from->transform_origin, sizeof(style->transform_origin));
	style->transform_origin_z = from->transform_origin_z;
	style->transform_set = from->transform_set;
	memcpy(style->translate_own, from->translate_own, sizeof(style->translate_own));
	style->translate_own_z = from->translate_own_z;
	memcpy(style->rotate_own, from->rotate_own, sizeof(style->rotate_own));
	memcpy(style->scale_own, from->scale_own, sizeof(style->scale_own));
	style->transform_own = from->transform_own;
}

/* Tells whether two boxes paint the same values of what layout_box_patch_paint gives a box (a text box has its element's). */
int
layout_box_paint_same(
	const struct layout_box *box,
	const struct layout_box *other)
{
	return box_styles_paint_same(box->style, other->style);
}

/* Tells whether two styles have the same values of what box_patch_colors gives a box, but whether it is shown and what an svg is drawn of. */
static int
box_styles_paint_same(
	const struct css_style *style,
	const struct css_style *with)
{
	/* The colors and the opacity. */
	if (style->background_color != with->background_color || style->outline_color != with->outline_color || style->opacity != with->opacity)
		return 0;
	if (style->color != with->color || style->paint_color != with->paint_color || style->column_rule_color != with->column_rule_color)
		return 0;
	if (style->spaced_colors != with->spaced_colors)
		return 0;
	if (style->background_gradient != with->background_gradient || style->mask_gradient != with->mask_gradient || style->border_image != with->border_image)
		return 0;
	if (memcmp(style->border_color, with->border_color, sizeof(style->border_color)) != 0)
		return 0;

	/* The place and size of the background, and the place of the content. */
	if (memcmp(style->background_position, with->background_position, sizeof(style->background_position)) != 0 ||
	    memcmp(style->background_size, with->background_size, sizeof(style->background_size)) != 0 ||
	    style->background_size_keyword != with->background_size_keyword ||
	    memcmp(style->mask_position, with->mask_position, sizeof(style->mask_position)) != 0 ||
	    memcmp(style->mask_size, with->mask_size, sizeof(style->mask_size)) != 0 ||
	    style->mask_size_keyword != with->mask_size_keyword ||
	    memcmp(style->object_position, with->object_position, sizeof(style->object_position)) != 0)
		return 0;
	if ((style->background_more == NULL) != (with->background_more == NULL) ||
	    (style->background_more != NULL && memcmp(style->background_more, with->background_more, sizeof(*style->background_more)) != 0))
		return 0;
	if ((style->mask_more == NULL) != (with->mask_more == NULL) ||
	    (style->mask_more != NULL && memcmp(style->mask_more, with->mask_more, sizeof(*style->mask_more)) != 0))
		return 0;

	/* The outline, the corners, and the colors and the shadow of the text and its decoration. */
	if (style->outline_width != with->outline_width || style->outline_style != with->outline_style ||
	    style->outline_style_declared != with->outline_style_declared ||
	    style->outline_style_auto != with->outline_style_auto)
		return 0;
	if (style->outline_offset != with->outline_offset || memcmp(style->radius, with->radius, sizeof(style->radius)) != 0)
		return 0;
	if (style->text_decoration_color != with->text_decoration_color || style->text_decoration_current_color != with->text_decoration_current_color)
		return 0;
	if (style->text_emphasis_color != with->text_emphasis_color || style->text_emphasis_current_color != with->text_emphasis_current_color)
		return 0;
	if (style->text_fill_color != with->text_fill_color || style->text_fill_set != with->text_fill_set ||
	    style->text_stroke_color != with->text_stroke_color || style->text_stroke_set != with->text_stroke_set)
		return 0;
	if (style->accent_color != with->accent_color || style->accent_set != with->accent_set)
		return 0;
	if (style->caret_color != with->caret_color || style->caret_set != with->caret_set)
		return 0;
	if (style->text_shadow_count != with->text_shadow_count || memcmp(style->text_shadows, with->text_shadows, sizeof(style->text_shadows)) != 0)
		return 0;

	/* The shadows, by what they are (each box has a copy of its own). */
	if (style->shadow_count != with->shadow_count)
		return 0;
	if (style->shadow_count > 0 && memcmp(style->shadows, with->shadows, (size_t)style->shadow_count * sizeof(*style->shadows)) != 0)
		return 0;
	return 1;
}

/*
 * Gives a box the values of what is painted of it that a style of its
 * element has (the ones css_style_paint_only lets differ but the custom
 * properties, which no box reads): the box stays what it was made of and
 * is only painted differently.  The shadows are written over the box's own
 * copy of them when they fit in it, so that a change of them that comes
 * and goes takes no more of the tree's arena each time; otherwise they are
 * copied into the arena.  Returns 0, or ENOMEM (the box keeps its shadows,
 * and has the other values).
 */
static int
box_patch_colors(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *from)
{
	struct css_style *style;
	struct css_shadow *shadows;

	/* The colors, the opacity, and whether it is shown (an <img>'s alone changes: page_paint_patch_walk). */
	style = layout_style_own(tree, box);
	if (style == NULL)
		return ENOMEM;
	style->background_color = from->background_color;
	memcpy(style->border_color, from->border_color, sizeof(style->border_color));
	style->outline_color = from->outline_color;
	style->column_rule_color = from->column_rule_color;
	style->opacity = from->opacity;
	style->visibility = from->visibility;

	/* The place and size of the background and of the mask, and the place of the content. */
	memcpy(style->background_position, from->background_position, sizeof(style->background_position));
	memcpy(style->background_size, from->background_size, sizeof(style->background_size));
	style->background_size_keyword = from->background_size_keyword;
	memcpy(style->mask_position, from->mask_position, sizeof(style->mask_position));
	memcpy(style->mask_size, from->mask_size, sizeof(style->mask_size));
	style->mask_size_keyword = from->mask_size_keyword;
	memcpy(style->object_position, from->object_position, sizeof(style->object_position));

	/* The lists of the layers (only their places and sizes, and the gradients of the layers, differ): over the box's own copy, which box_own_effects made. */
	if (style->background_more != NULL && from->background_more != NULL)
		memcpy((struct css_background_more *)style->background_more, from->background_more, sizeof(*style->background_more));
	if (style->mask_more != NULL && from->mask_more != NULL)
		memcpy((struct css_mask_more *)style->mask_more, from->mask_more, sizeof(*style->mask_more));

	/* The outline, which colors were currentcolor, the corners, and the colors and the shadow of the text and its decoration. */
	style->outline_width = from->outline_width;
	style->outline_width_cascaded = from->outline_width_cascaded;
	style->outline_style = from->outline_style;
	style->outline_style_declared = from->outline_style_declared;
	style->outline_style_auto = from->outline_style_auto;
	style->outline_offset = from->outline_offset;
	style->current_colors = from->current_colors;
	memcpy(style->radius, from->radius, sizeof(style->radius));
	style->text_decoration_color = from->text_decoration_color;
	style->text_decoration_current_color = from->text_decoration_current_color;
	style->text_emphasis_color = from->text_emphasis_color;
	style->text_emphasis_current_color = from->text_emphasis_current_color;
	style->text_fill_color = from->text_fill_color;
	style->text_fill_set = from->text_fill_set;
	style->text_stroke_color = from->text_stroke_color;
	style->text_stroke_set = from->text_stroke_set;
	style->accent_color = from->accent_color;
	style->accent_set = from->accent_set;
	style->caret_color = from->caret_color;
	style->caret_set = from->caret_set;
	memcpy(style->text_shadows, from->text_shadows, sizeof(style->text_shadows));
	style->text_shadow_count = from->text_shadow_count;

	/* The color, the written color spaces, and what an inline svg's picture is drawn of. */
	style->color = from->color;
	style->paint_color = from->paint_color;
	style->spaced_colors = from->spaced_colors;
	css_style_svg_paint_take(style, from);

	/* The gradients of the background, the mask and the border image: the layout reads only whether there is one, and they are drawn of the style each time. */
	if (style->background_gradient != NULL && from->background_gradient != NULL)
		style->background_gradient = from->background_gradient;
	if (style->mask_gradient != NULL && from->mask_gradient != NULL)
		style->mask_gradient = from->mask_gradient;
	if (style->border_image != NULL && from->border_image != NULL && style->border_image->gradient != NULL && from->border_image->gradient != NULL)
		style->border_image = from->border_image;

	/* No shadow. */
	if (from->shadows == NULL || from->shadow_count <= 0) {
		style->shadows = NULL;
		style->shadow_count = 0;
		return 0;
	}

	/* The same shadows. */
	if (style->shadows != NULL && style->shadow_count == from->shadow_count &&
	    memcmp(style->shadows, from->shadows, (size_t)from->shadow_count * sizeof(*from->shadows)) == 0)
		return 0;

	/* Room for them: the box's own copy (box_own_effects made it in the tree's arena, and only the box points at it), or a new one. */
	if (style->shadows != NULL && style->shadow_count >= from->shadow_count) {
		shadows = (struct css_shadow *)style->shadows;
	} else {
		shadows = wb_arena_alloc(&tree->arena, (size_t)from->shadow_count * sizeof(*shadows));
		if (shadows == NULL)
			return ENOMEM;
	}

	/* The shadows written there. */
	memcpy(shadows, from->shadows, (size_t)from->shadow_count * sizeof(*shadows));
	style->shadows = shadows;
	style->shadow_count = from->shadow_count;

	/* Succeeded: the box paints the style's values. */
	return 0;
}

/*
 * Tells whether a box has the values a style of its element has of what is
 * painted of it, but for its transform: those box_patch_colors gives.
 */
int
layout_box_paint_alike(
	const struct layout_box *box,
	const struct css_style *from)
{
	return box_styles_paint_same(box->style, from) && box->style->visibility == from->visibility && css_style_svg_paint_same(box->style, from);
}

/* What of a box's style decides whether it is a layer, and whether the boxes inside it can be (layout_is_layered). */
static int
box_stacking_key(
	const struct layout_box *box)
{
	return layout_makes_context(box) | (layout_paints_effect(box) << 1) | (css_style_preserves_3d(box->style) << 2);
}

/*
 * Tells whether a table cell holds nothing: no box and no text but white
 * space that collapses (what empty-cells: hide leaves unpainted).
 */
int
layout_cell_blank(
	const struct layout_box *box)
{
	const struct layout_box *child;
	int whitespace;

	/* Any box, or any character that is kept, is something in the cell. */
	for (child = box->first_child; child != NULL; child = child->next) {
		whitespace = box_is_whitespace(child);
		if (!whitespace)
			return 0;
	}

	/* The cell is empty. */
	return 1;
}

/*
 * Gives a box the values of what is painted of it that a style of its
 * element has (box_patch_colors), and the style's transform when it is a new
 * one (layout_box_paint_patchable said the box can take it): the box and
 * what is inside it move to where the final pass of a layout would put them
 * (box_transform_place), and the rest of the transform is painted.
 * The functions of the transform are written over the box's own copy of
 * them when they fit in it (box_own_effects made it, and only the box points
 * at it), as the shadows are.  The box and the boxes above it then no longer
 * stand for what their layout recorded (another tree takes none of them as
 * it is, and no flex container puts back what it remembers of them: what it
 * remembers is of the box as it was).  Returns 0, or ENOMEM (the box may have
 * the new colors, but keeps its transform and its place).
 */
int
layout_box_patch_paint(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *from)
{
	struct css_style *style;
	struct css_transform_op *ops;
	struct layout_box *up;
	layout_unit moved_x;
	layout_unit moved_y;
	int skipped;
	int replayed;
	int moving;
	int stacking;
	int error;

	/* What a point can hit may move: the reaches kept for the searches are forgotten, whatever is patched. */
	tree->hit_serial = 0;

	/* Room for the functions of a new transform, before anything changes. */
	style = layout_style_own(tree, box);
	if (style == NULL)
		return ENOMEM;
	moving = layout_box_transform_differs(box, from);
	ops = NULL;
	if (moving && from->transform_ops != NULL && from->transform_op_count > 0) {
		if (style->transform_ops != NULL && style->transform_op_count >= from->transform_op_count) {
			ops = (struct css_transform_op *)style->transform_ops;
		} else {
			ops = wb_arena_alloc(&tree->arena, (size_t)from->transform_op_count * sizeof(*ops));
			if (ops == NULL)
				return ENOMEM;
		}
	}

	/* The colors, the opacity and the shadows (the painting order the tree keeps is made again when they change whether the box is a layer or keeps those inside it from being ones). */
	stacking = box_stacking_key(box);
	error = box_patch_colors(tree, box, from);
	if (box_stacking_key(box) != stacking)
		tree->stack_kept = 0;
	if (error != 0 || !moving)
		return error;

	/* The new transform: the box where it puts it, and what is inside it moved as far as the box moved. */
	box_transform_take(style, from, ops);
	if (box_stacking_key(box) != stacking)
		tree->stack_kept = 0;
	box_transform_place(box, &moved_x, &moved_y);
	if (moved_x != 0 || moved_y != 0) {
		skipped = box->reuse_skipped;
		replayed = box->replayed;
		layout_reuse_shift(box, moved_x, moved_y);
		box->reuse_skipped = skipped;
		box->replayed = replayed;
	}

	/* What the layout recorded of the box and of the boxes above it is not what they are now. */
	for (up = box; up != NULL; up = up->parent) {
		up->reuse_recorded = 0;
		if (up->memo != NULL)
			up->memo->current = 0;
	}

	/* What a box left out of the document's height holds may have come into view, and what reached below the root's box may have moved. */
	if (tree->before_start_bottom > tree->document_base || (moved_y != 0 && tree->document_height > tree->document_base))
		box_document_measure(tree);

	/* Succeeded: the box paints the style's values where its transform puts it. */
	return 0;
}

/*
 * Finds the image of every layer of a box's multiple background and keeps them in the tree's arena (the first
 * layer's is the one the box found already).  Returns 0 or ENOMEM.
 */
static int
box_find_layer_images(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct css_background_layer layer;
	const struct img_bitmap **images;
	int layers;
	int index;

	/* One entry for each layer, empty until an image is found. */
	layers = css_background_layer_count(box->style);
	images = wb_arena_zalloc(&tree->arena, (size_t)layers * sizeof(*images));
	if (images == NULL)
		return ENOMEM;

	/* The first layer is the box's own background; the others look their URL up. */
	images[0] = box->background;
	for (index = 1; index < layers; index++) {
		css_background_layer(box->style, index, &layer);
		if (layer.image == NULL || tree->url_lookup == NULL)
			continue;
		images[index] = tree->url_lookup(tree->image_context, tree->document, layer.image);
	}

	/* Succeeded: the box has the images of its layers. */
	box->background_layers = images;
	return 0;
}

/* Tells whether a box paints a background image or gradient in any layer (a background color is not asked). */
int
layout_box_has_background(
	const struct layout_box *box)
{
	struct css_background_layer layer;
	int layers;
	int index;

	/* The first layer's image. */
	if (box->background != NULL)
		return 1;

	/* One layer: the style's own gradient. */
	if (box->style->background_more == NULL)
		return box->style->background_gradient != NULL;

	/* A gradient or an image in any layer. */
	layers = css_background_layer_count(box->style);
	for (index = 0; index < layers; index++) {
		css_background_layer(box->style, index, &layer);
		if (layer.gradient != NULL)
			return 1;
		if (index > 0 && box->background_layers != NULL && box->background_layers[index] != NULL)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether a length is max-content, min-content or fit-content. */
static int
box_intrinsic_unit(
	int unit)
{
	return unit == CSS_UNIT_MAX_CONTENT || unit == CSS_UNIT_MIN_CONTENT || unit == CSS_UNIT_FIT_CONTENT;
}

/*
 * Tells whether the layout writes the style of an element's box or an anonymous one: from its style, its element
 * (NULL for an anonymous box), the box it goes in (NULL for the root) and what was found of it (replaced, out of
 * the flow, floating (CSS_FLOAT_NONE when not) and atomic).
 */
static int
box_writable(
	const struct css_style *style,
	const struct dom_node *node,
	const struct layout_box *parent,
	int replaced,
	int out_of_flow,
	int floating,
	int atomic)
{
	const struct dom_element *element;

	/* The root takes its body's flow. */
	if (parent == NULL)
		return LAYOUT_WRITABLE_YES;

	/* A grid container has its repeats, its implicit tracks and its lines written. */
	if (style->display == CSS_DISPLAY_GRID || style->display == CSS_DISPLAY_INLINE_GRID)
		return LAYOUT_WRITABLE_YES;

	/* An item of a flex or grid container (in the flow or out of it) is laid out at the sizes the container gives, and has its lines resolved. */
	if (parent->style->display == CSS_DISPLAY_FLEX || parent->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    parent->style->display == CSS_DISPLAY_GRID || parent->style->display == CSS_DISPLAY_INLINE_GRID)
		return LAYOUT_WRITABLE_YES;

	/* A table cell is laid out at the width of its column; a caption is measured. */
	if (style->display == CSS_DISPLAY_TABLE_CELL || style->display == CSS_DISPLAY_TABLE_CAPTION)
		return LAYOUT_WRITABLE_YES;

	/* A box out of the flow, floating, atomic or replaced shrinks to fit or is placed by its insets. */
	if (out_of_flow || floating != CSS_FLOAT_NONE || atomic || replaced)
		return LAYOUT_WRITABLE_YES;

	/* A width or a minimum width of the content is measured with the width written. */
	if (box_intrinsic_unit(style->width.unit) || box_intrinsic_unit(style->min_width.unit))
		return LAYOUT_WRITABLE_YES;

	/* A percentage or stretch height is written as pixels or auto for the descendants. */
	if (css_length_relative(&style->height) || style->height.unit == CSS_UNIT_STRETCH)
		return LAYOUT_WRITABLE_YES;

	/* A block-level button fits its content. */
	if (node != NULL && node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BUTTON)
			return LAYOUT_WRITABLE_YES;
	}

	/* Anything else is only read. */
	return LAYOUT_WRITABLE_NO;
}

/* Marks a box as one the layout writes the style of (counted when it was not). */
static void
box_mark_writable(
	struct layout_tree *tree,
	struct layout_box *box)
{
	if (box->writable != LAYOUT_WRITABLE_NO)
		return;
	box->writable = LAYOUT_WRITABLE_YES;
	wb_stats_add(WB_STAT_LAYOUT_BOXES_WRITABLE_COUNT, 1);

	/* Its own copy now, before the layout reads its style; without memory for it the first write tries again and reports it (layout_style_w). */
	(void)layout_style_own(tree, box);
}

/*
 * Marks the boxes of a block's inline content (not those inside a block in it) as ones the layout writes: the
 * pieces of its first line take the ::first-line's line height for a while (inline.c).
 */
static void
box_mark_first_line(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;

	/* Each child, down into an inline box but not into a block. */
	child = box->first_child;
	while (child != NULL) {
		box_mark_writable(tree, child);
		if (child->kind == LAYOUT_INLINE && child->first_child != NULL) {
			child = child->first_child;
			continue;
		}

		/* Across, or up to the next of an inline box it is in. */
		while (child->next == NULL && child->parent != box)
			child = child->parent;
		child = child->next;
	}
}

/*
 * Picks the fonts the boxes the build made draw with (the chains of
 * composites they draw from) and asks for the declared faces their
 * characters need, walking the boxes in the order of the tree.  The text
 * system's state a measure of the text would change (the chains it adds,
 * the faces it makes wanted and so the slots they open in) is then changed
 * here, in one order, and the layout that measures (in whatever order or on
 * whatever thread) finds it so.  A page without declared faces has nothing
 * to pick: its fonts are the default faces.
 *
 * A box taken from the previous tree was done when that tree was built, and
 * stays done while the declared and failed faces are as they were then (the
 * text system's prepare_serial is the one the previous tree was prepared
 * under): asking for a face that is not opened changes nothing another box
 * asks for, and when a face opens its range's boxes are marked and rebuilt
 * (so they are prepared again, and may ask for a later member if the file
 * lacks a glyph).  When a face was declared, given auto-weight or failed
 * since, every box is done again.  The number the tree was prepared under is
 * kept only when the walk itself opened nothing (select_serial unchanged,
 * else the next tree does every box again).
 */
static void
box_fonts_prepare(
	struct layout_tree *tree,
	const struct layout_tree *previous)
{
	struct text_font font;
	struct layout_box *box;
	uint64_t prepare_serial;
	uint64_t select_serial;
	int every;
	int mine;

	/* Nothing is declared: no family has a composite. */
	prepare_serial = text_prepare_serial(tree->text);
	select_serial = text_select_serial(tree->text);
	if (text_family_count(tree->text) == 0) {
		tree->font_prepared = prepare_serial;
		return;
	}

	/* Every box, unless the previous tree was prepared under the declared/failed faces there are now. */
	every = previous == NULL || previous->text != tree->text || previous->font_scope != tree->font_scope ||
	    previous->font_prepared != prepare_serial;

	/*
	 * Each box the build made, down first, then across, then up to the next of an ancestor.  A box taken from the
	 * previous tree is taken with every box under it, which are passed over, but for a list item the build gave
	 * another marker.  An inline-level box taken under a box the build made is on lines of that box, whose strut is
	 * its font.
	 */
	box = tree->root;
	while (box != NULL) {
		mine = every || box->born == tree->serial;
		if (mine || box->marker_length != 0)
			box_fonts_prepare_box(tree, box);
		else if (box->parent != NULL && box->parent->born == tree->serial && box_fonts_inline_level(box))
			layout_font_of(tree, box->parent->style, &font);
		if (box->first_child != NULL && (mine || tree->marker_taken)) {
			box = box->first_child;
			continue;
		}
		while (box != tree->root && box->next == NULL)
			box = box->parent;
		if (box == tree->root)
			break;
		box = box->next;
	}
	tree->font_prepared = 0;
	if (text_select_serial(tree->text) == select_serial)
		tree->font_prepared = prepare_serial;
}

/*
 * Picks the fonts a box's layout draws with, as the layout picks them: a
 * text box's for its characters, an inline box's for its edges, the block
 * an inline-level box is in for its lines' strut, a box's first line's,
 * a list item's for its marker (and the space after it), a control's for
 * its text.  Each pick makes the first available face of the font wanted;
 * the characters of a text and of a marker make the faces they need wanted.
 */
static void
box_fonts_prepare_box(
	struct layout_tree *tree,
	const struct layout_box *box)
{
	static const uint16_t space = 0x20U;
	struct text_font font;

	/* The box's own font, where its layout draws with it. */
	if (box->kind == LAYOUT_TEXT || box->kind == LAYOUT_INLINE || box->kind == LAYOUT_LINE_BREAK ||
	    box->control != DOM_CONTROL_NONE || box->marker_length != 0) {
		layout_font_of(tree, box->style, &font);
		if (box->kind == LAYOUT_TEXT && box->text != NULL && box->text_length != 0)
			text_want_faces(tree->text, &font, box->text, box->text_length);
		if (box->marker_length != 0) {
			if (box->marker_style != NULL)
				layout_font_of(tree, box->marker_style, &font);
			text_want_faces(tree->text, &font, box->marker, box->marker_length);
			text_want_faces(tree->text, &font, &space, 1);
		}
	}

	/* The first line's font. */
	if (box->first_line_style != NULL)
		layout_font_of(tree, box->first_line_style, &font);

	/* The strut of the lines an inline-level box is on is the font of the box they are in. */
	if (box->parent != NULL && box_fonts_inline_level(box))
		layout_font_of(tree, box->parent->style, &font);
}

/* Tells whether a box is on the lines of the box it is in: a text, an inline box, a line break, a replaced or an atomic inline-level box. */
static int
box_fonts_inline_level(
	const struct layout_box *box)
{
	return box->kind == LAYOUT_TEXT || box->kind == LAYOUT_INLINE || box->kind == LAYOUT_LINE_BREAK ||
	    box->kind == LAYOUT_REPLACED || box->atomic;
}

/* Marks every box of a vertical writing mode, and every box under one, as ones the layout writes the style of. */
static void
box_mark_vertical(
	struct layout_tree *tree)
{
	struct layout_box *box;
	int below;

	/* Each box, down first; a vertical one is marked with all under it, which the walk then passes over. */
	box = tree->root;
	while (box != NULL) {
		below = 1;
		if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
			box_mark_below(tree, box);
			below = 0;
		}
		if (below && box->first_child != NULL) {
			box = box->first_child;
			continue;
		}
		while (box != tree->root && box->next == NULL)
			box = box->parent;
		if (box == tree->root)
			break;
		box = box->next;
	}
}

/* Marks a box and every box under it (walked without recursion). */
static void
box_mark_below(
	struct layout_tree *tree,
	struct layout_box *top)
{
	struct layout_box *box;

	box = top;
	while (box != NULL) {
		box_mark_writable(tree, box);
		if (box->first_child != NULL) {
			box = box->first_child;
			continue;
		}
		while (box != top && box->next == NULL)
			box = box->parent;
		if (box == top)
			break;
		box = box->next;
	}
}

/* Tells whether a style needs a box to have tracks of its own: a grid container, or one with a template or implicit tracks of an engine's. */
static int
box_wants_own_tracks(
	const struct css_style *style)
{
	/* A grid container's repeats are written into its tracks. */
	if (style->display == CSS_DISPLAY_GRID || style->display == CSS_DISPLAY_INLINE_GRID)
		return 1;

	/* Any track that is not the static initial one is the engine's. */
	if (style->columns != NULL || style->rows != NULL)
		return 1;
	if (style->auto_columns != NULL && style->auto_columns != &css_intern_auto_track)
		return 1;
	if (style->auto_rows != NULL && style->auto_rows != &css_intern_auto_track)
		return 1;

	/* Everything else points at nothing or at the static value. */
	return 0;
}

/* Copies count tracks into a new, zeroed run of capacity tracks in the tree's arena (NULL when there is no memory). */
static struct css_track *
box_copy_tracks(
	struct layout_tree *tree,
	const struct css_track *tracks,
	int count,
	int capacity)
{
	struct css_track *copy;

	/* The run, zeroed so that the tracks past the count are as the style held them. */
	copy = wb_arena_zalloc(&tree->arena, (size_t)capacity * sizeof(*copy));
	if (copy == NULL)
		return NULL;

	/* The tracks the style has. */
	if (tracks != NULL && count > 0) {
		if (count > capacity)
			count = capacity;
		memcpy(copy, tracks, (size_t)count * sizeof(*copy));
	}

	/* Succeeded: the run is the box's. */
	return copy;
}

/* Appends a box as the last child of another. */
static void
box_append(
	struct layout_box *parent,
	struct layout_box *child)
{
	/* Links it at the end. */
	child->parent = parent;
	if (parent->last_child != NULL) {
		parent->last_child->next = child;
	} else {
		parent->first_child = child;
	}

	/* The child is the parent's last one now. */
	parent->last_child = child;
}

/*
 * Makes a flex container's children its items: each element child a
 * block-level box (an inline one, or an inline image, becomes a block; a
 * float stops floating), each run of text, line breaks and break
 * opportunities an anonymous block, and whitespace alone dropped.
 */
static int
box_flex_items(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct layout_box *next;
	struct layout_box *anonymous;
	struct css_style style;
	int whitespace;
	int breaks;

	/* The children are laid out by the flex layout, not in lines. */
	box->children_inline = 0;
	box_anonymous_style(box->style, &style);
	child = box->first_child;
	box->first_child = NULL;
	box->last_child = NULL;
	anonymous = NULL;
	while (child != NULL) {
		next = child->next;
		child->next = NULL;

		/* A box out of the flow stays as it is, and ends a run of text. */
		if (child->out_of_flow) {
			anonymous = NULL;
			box_append(box, child);
			child = next;
			continue;
		}

		/* An element's box is an item of its own, block-level whatever it was; a line break or a break opportunity is text. */
		breaks = box_is_break(child);
		if (child->kind != LAYOUT_TEXT && !breaks) {
			anonymous = NULL;
			child->floating = CSS_FLOAT_NONE;
			child->atomic = 0;
			if (child->kind == LAYOUT_INLINE || child->kind == LAYOUT_REPLACED)
				child->kind = LAYOUT_BLOCK;
			box_append(box, child);
			child = next;
			continue;
		}

		/* Whitespace alone between items is dropped (preserved or not). */
		whitespace = box_is_blank(child);
		if (anonymous == NULL && whitespace) {
			child = next;
			continue;
		}

		/* Text starts, or goes on in, an anonymous item. */
		if (anonymous == NULL) {
			anonymous = box_new(tree, LAYOUT_ANONYMOUS_BLOCK, NULL, &style, box_writable(&style, NULL, box, 0, 0, CSS_FLOAT_NONE, 0));
			if (anonymous == NULL)
				return ENOMEM;
			anonymous->children_inline = 1;
			box_append(box, anonymous);
		}

		/* The text goes into the anonymous item. */
		box_append(anonymous, child);
		child = next;
	}

	/* Succeeded: the children are all items. */
	return 0;
}

/* Tells whether a box takes part in inline formatting. */
static int
box_is_inline_level(
	const struct layout_box *box)
{
	/* Inline boxes, text, line breaks, inline replaced boxes and inline blocks. */
	if (box->kind == LAYOUT_INLINE || box->kind == LAYOUT_TEXT || box->kind == LAYOUT_LINE_BREAK)
		return 1;
	if (box->kind == LAYOUT_REPLACED)
		return 1;
	if (box->atomic)
		return 1;

	/* Blocks are block-level. */
	return 0;
}

/* Tells whether a box is a line break's or a break opportunity's (a <br>'s or a <wbr>'s). */
static int
box_is_break(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* The line break has a kind of its own; the break opportunity is an inline box known by its element. */
	if (box->kind == LAYOUT_LINE_BREAK)
		return 1;
	if (box->kind != LAYOUT_INLINE || box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_WBR;
}

/* Tells whether a box is text of nothing but spaces, tabs and line feeds, whether or not they collapse. */
static int
box_is_blank(
	const struct layout_box *box)
{
	size_t index;

	if (box->kind != LAYOUT_TEXT)
		return 0;
	for (index = 0; index < box->text_length; index++) {
		if (!text_is_space(box->text[index]))
			return 0;
	}
	return 1;
}

/* Tells whether a box is text of nothing but collapsible whitespace. */
static int
box_is_whitespace(
	const struct layout_box *box)
{
	size_t index;
	int space;

	/* Only text can be whitespace, and only where whitespace collapses. */
	if (box->kind != LAYOUT_TEXT)
		return 0;
	if (css_white_space_preserves(box->style->white_space))
		return 0;

	/* Every character must be a space, tab or line feed; where line feeds break lines, one is a forced break that stays. */
	for (index = 0; index < box->text_length; index++) {
		space = text_is_space(box->text[index]);
		if (!space)
			return 0;
		if (box->text[index] == 0x0aU && css_white_space_breaks(box->style->white_space))
			return 0;
	}

	/* The text is all whitespace. */
	return 1;
}

/*
 * Fixes a box's children after they are built: an inline box with block
 * children becomes a block, and a block with both kinds of children wraps
 * each run of inline children in an anonymous block.
 */
static int
box_fix_children(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct layout_box *next;
	struct layout_box *anonymous;
	struct css_style style;
	int has_block;
	int has_inline;
	int inline_level;
	int whitespace;
	int error;
	int split;
	int seen_block;
	int lead_text;
	struct layout_box *scan;
	struct layout_box *waiting;

	/* Looks at the kinds of children (those out of the flow and floats count as neither). */
	has_block = 0;
	has_inline = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		child->static_before_lines = 0;
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;
		inline_level = box_is_inline_level(child);
		whitespace = box_is_whitespace(child);
		if (!inline_level)
			has_block = 1;
		if (inline_level && !whitespace)
			has_inline = 1;
	}

	/* The parts of tables, and the anonymous table boxes they need; a table whose borders collapse resolves them. */
	error = box_table_fix(tree, box);
	if (error == 0 && (box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE) &&
	    box->style->border_collapse)
		error = layout_table_collapse(tree, box);
	if (error != 0)
		return error;

	/* The kinds of children again, as the table's fix-ups left them. */
	has_block = 0;
	has_inline = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;
		inline_level = box_is_inline_level(child);
		whitespace = box_is_whitespace(child);
		if (!inline_level)
			has_block = 1;
		if (inline_level && !whitespace)
			has_inline = 1;
	}

	/* A flex or grid container's children are its items. */
	if (box->kind != LAYOUT_INLINE && (box->style->display == CSS_DISPLAY_FLEX ||
	    box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID)) {
		error = box_flex_items(tree, box);
		return error;
	}

	/* An inline child that holds blocks puts its runs of inline content around them among this box's children. */
	if (has_block) {
		error = box_split_hoist(tree, box);
		if (error != 0)
			return error;
		has_inline = 0;
		for (child = box->first_child; child != NULL; child = child->next) {
			if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
				continue;
			if (box_is_inline_level(child) && !box_is_whitespace(child))
				has_inline = 1;
		}
	}

	/* An inline box holding blocks is laid out as a block in this pass. */
	split = 0;
	if (box->kind == LAYOUT_INLINE && has_block) {
		box->kind = LAYOUT_BLOCK;
		split = 1;
	}

	/* Only inline children: the box lays them out in lines. */
	if (!has_block) {
		box->children_inline = 1;
		return 0;
	}

	/* Only block children (and whitespace between them): the whitespace goes. */
	box_anonymous_style(box->style, &style);
	child = box->first_child;
	box->first_child = NULL;
	box->last_child = NULL;
	anonymous = NULL;

	/* An inside list marker is an inline box before the list item's first child. */
	if (box->style->display == CSS_DISPLAY_LIST_ITEM && box->style->list_style_inside &&
	    layout_has_marker(box)) {
		anonymous = box_new(tree, LAYOUT_ANONYMOUS_BLOCK, NULL, &style, box_writable(&style, NULL, box, 0, 0, CSS_FLOAT_NONE, 0));
		if (anonymous == NULL)
			return ENOMEM;
		anonymous->children_inline = 1;
		box_append(box, anonymous);
	}
	seen_block = 0;
	lead_text = 0;
	waiting = NULL;

	/* The text of a cut box before its first block continues its parent's line, so the whitespace in it is kept. */
	if (split) {
		for (scan = child; scan != NULL; scan = scan->next) {
			if (scan->out_of_flow || scan->floating != CSS_FLOAT_NONE)
				continue;
			if (!box_is_inline_level(scan))
				break;
			if (!box_is_whitespace(scan))
				lead_text = 1;
		}
	}
	while (child != NULL) {
		next = child->next;
		child->next = NULL;
		inline_level = box_is_inline_level(child);

		/* A box out of the flow or a float stays where it is among the others, and ends nothing. */
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE) {
			if (anonymous != NULL) {
				box_append(anonymous, child);
			} else {
				box_append(box, child);
				if (waiting == NULL)
					waiting = child;
			}

			/* On to the next child. */
			child = next;
			continue;
		}

		/* A block ends the anonymous block before it. */
		if (!inline_level) {
			anonymous = NULL;
			waiting = NULL;
			seen_block = 1;
			box_append(box, child);
			child = next;
			continue;
		}

		/* Whitespace between blocks is dropped; other inline content goes into an anonymous block. */
		whitespace = box_is_whitespace(child);
		if (anonymous == NULL && (whitespace || !has_inline) && !(split && !seen_block && lead_text)) {
			child = next;
			continue;
		}

		/* Inline content after a block starts a new anonymous block. */
		if (anonymous == NULL) {
			anonymous = box_new(tree, LAYOUT_ANONYMOUS_BLOCK, NULL, &style, box_writable(&style, NULL, box, 0, 0, CSS_FLOAT_NONE, 0));
			if (anonymous == NULL)
				return ENOMEM;
			anonymous->children_inline = 1;

			/* The boxes out of the flow since the last block stand where its lines start. */
			for (; waiting != NULL; waiting = waiting->next)
				waiting->static_before_lines = 1;
			box_append(box, anonymous);
		}

		/* The inline content goes into the anonymous block. */
		box_append(anonymous, child);
		child = next;
	}

	/* Succeeded: the children are all blocks. */
	return 0;
}

/*
 * Takes out of the style of a box cut around its blocks what applies to a block and not to an inline box: the
 * sizes, the aspect ratio, the transform, the overflow, the size, layout and paint containment and the columns
 * (CSS 2.1 10.3.1 and 10.6.1, css-transforms-1 transformable element, css-overflow-3, css-contain-2,
 * css-multicol-1).  The style as given is kept for scripts and transitions.  Returns 0 or ENOMEM.
 */
static int
box_split_inline(
	struct layout_tree *tree,
	struct layout_box *split)
{
	struct css_style *given;
	struct css_style *style;
	struct css_length length;

	given = wb_arena_alloc(&tree->arena, sizeof(*given));
	if (given == NULL)
		return ENOMEM;
	*given = *split->style;
	split->split_style = given;
	box_mark_writable(tree, split);
	style = layout_style_own(tree, split);
	if (style == NULL)
		return ENOMEM;
	length.value = 0.0f;
	length.offset = 0.0f;
	length.unit = CSS_UNIT_AUTO;
	style->width = length;
	style->height = length;
	style->min_width = length;
	style->min_height = length;
	length.unit = CSS_UNIT_NONE;
	style->max_width = length;
	style->max_height = length;
	style->aspect_ratio = 0.0f;
	style->aspect_auto = 1;
	style->transform_ops = NULL;
	style->transform_op_count = 0;
	style->transform_set = 0;
	style->transform_own = 0;
	style->perspective.unit = CSS_UNIT_NONE;
	style->transform_3d = 0;
	style->backface_hidden = 0;
	style->offset_rotate = 0.0f;
	style->offset_rotate_fixed = 0;
	style->offset_path = NULL;
	memset(&style->offset_distance, 0, sizeof(style->offset_distance));
	style->offset_position_kind = 0;
	memset(style->offset_position, 0, sizeof(style->offset_position));
	style->offset_anchor_set = 0;
	memset(style->offset_anchor, 0, sizeof(style->offset_anchor));
	style->overflow_x = CSS_OVERFLOW_VISIBLE;
	style->overflow_y = CSS_OVERFLOW_VISIBLE;
	style->contain &= 8U;
	style->content_visibility = 0;
	style->multicol_count = 0;
	style->multicol_width = 0.0f;
	return 0;
}

/* Makes a part of a box cut around its blocks: a box of the same node and style, with no edge on the sides of edges. */
static struct layout_box *
box_split_part(
	struct layout_tree *tree,
	struct layout_box *split,
	int edges)
{
	struct layout_box *part;

	part = box_new(tree, LAYOUT_INLINE, split->node, split->style, box_writable(split->style, split->node, split->parent, 0, 0, CSS_FLOAT_NONE, 0));
	if (part == NULL)
		return NULL;
	part->children_inline = 1;
	part->split_part = edges;
	part->split_of = split;
	return part;
}

/* Moves all the children of a box to the end of a part's. */
static void
box_split_take(
	struct layout_box *part,
	struct layout_box *from)
{
	struct layout_box *inner;
	struct layout_box *next;

	inner = from->first_child;
	from->first_child = NULL;
	from->last_child = NULL;
	while (inner != NULL) {
		next = inner->next;
		inner->next = NULL;
		box_append(part, inner);
		inner = next;
	}
}

/* Moves a cut box's children from walk up to stop (not included) into a part: the content of each anonymous block, and the others themselves. */
static void
box_split_move(
	struct layout_box *part,
	struct layout_box *walk,
	struct layout_box *stop)
{
	struct layout_box *next;

	while (walk != stop) {
		next = walk->next;
		walk->next = NULL;
		if (walk->kind == LAYOUT_ANONYMOUS_BLOCK)
			box_split_take(part, walk);
		else
			box_append(part, walk);
		walk = next;
	}
}

/* Tells whether a cut inline box has a margin, a border or a padding at its start (or its end) in its line, which makes a line there though nothing else is on it. */
static int
box_split_edge(
	const struct layout_box *split,
	int end)
{
	const struct css_style *style;
	int side;

	/* The side the start or the end is on. */
	style = split->style;
	side = (style->direction == CSS_DIRECTION_RTL) == end ? CSS_LEFT : CSS_RIGHT;

	/* Any of the three. */
	if (style->margin[side].unit != CSS_UNIT_AUTO && (style->margin[side].value != 0.0f || style->margin[side].offset != 0))
		return 1;
	return style->border_width[side] > 0.0f || style->padding[side].value != 0.0f || style->padding[side].offset != 0;
}

/* Moves the inline runs before the first block and after the last of each cut child into parts of it among the children. */
static int
box_split_hoist(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct layout_box *walk;
	struct layout_box *part;
	struct layout_box *first_block;
	struct layout_box *last_block;
	struct layout_box *prev;

	prev = NULL;
	for (child = box->first_child; child != NULL; prev = child, child = child->next) {
		if (!layout_inline_split(child) || child->split_done)
			continue;
		child->split_done = 1;
		if (box_split_inline(tree, child) != 0)
			return ENOMEM;
		first_block = NULL;
		last_block = NULL;
		for (walk = child->first_child; walk != NULL; walk = walk->next) {
			if (walk->out_of_flow || walk->floating || walk->kind == LAYOUT_ANONYMOUS_BLOCK)
				continue;
			if (first_block == NULL)
				first_block = walk;
			last_block = walk;
		}
		if (first_block == NULL)
			continue;

		/* The content of the anonymous blocks between blocks goes in parts with no edge. */
		for (walk = first_block->next; first_block != last_block && walk != NULL && walk != last_block; walk = walk->next) {
			if (walk->kind != LAYOUT_ANONYMOUS_BLOCK)
				continue;
			part = box_split_part(tree, child, 3);
			if (part == NULL)
				return ENOMEM;
			box_split_take(part, walk);
			box_append(walk, part);
		}

		/* The lead: what comes before the first block, if an anonymous block is among it or the box has an edge there. */
		for (walk = child->first_child; walk != first_block && walk->kind != LAYOUT_ANONYMOUS_BLOCK; walk = walk->next)
			;
		if (walk != first_block || box_split_edge(child, 0)) {
			part = box_split_part(tree, child, 2);
			if (part == NULL)
				return ENOMEM;
			walk = child->first_child;
			child->first_child = first_block;
			box_split_move(part, walk, first_block);
			part->parent = box;
			part->next = child;
			if (prev == NULL)
				box->first_child = part;
			else
				prev->next = part;
			child->split_lead = part;
		}

		/* The tail, in the same way. */
		for (walk = last_block->next; walk != NULL && walk->kind != LAYOUT_ANONYMOUS_BLOCK; walk = walk->next)
			;
		if (walk != NULL || box_split_edge(child, 1)) {
			part = box_split_part(tree, child, 1);
			if (part == NULL)
				return ENOMEM;
			walk = last_block->next;
			last_block->next = NULL;
			child->last_child = last_block;
			box_split_move(part, walk, NULL);
			part->parent = box;
			part->next = child->next;
			child->next = part;
			if (box->last_child == child)
				box->last_child = part;
			child->split_tail = part;
			child = part;
		}
	}
	return 0;
}

/*
 * Fixes the parts of tables in a box's children: a table
 * takes its row groups' rows as its own (the groups themselves are left
 * out), a table, a row group and a row wrap what is not theirs in
 * anonymous rows and cells, and another box wraps its runs of rows and
 * cells in anonymous tables.  A flex or grid container's rows and cells
 * are its items instead.
 */
static int
box_table_fix(
	struct layout_tree *tree,
	struct layout_box *box)
{
	int display;
	int error;

	/* An inline parent wraps its runs of table parts in anonymous inline-tables. */
	if (box->kind == LAYOUT_INLINE) {
		error = box_wrap_tables(tree, box);
		return error;
	}

	/* What the box is. */
	display = box->style->display;

	/* A table's, a row group's or a row's children. */
	if (display == CSS_DISPLAY_TABLE || display == CSS_DISPLAY_INLINE_TABLE || display == CSS_DISPLAY_TABLE_ROW_GROUP ||
	    display == CSS_DISPLAY_TABLE_ROW) {
		error = box_table_children(tree, box);
		return error;
	}

	/* A flex or grid container's rows and cells are items. */
	if (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* Another box: its runs of table parts in anonymous tables. */
	error = box_wrap_tables(tree, box);
	return error;
}

/*
 * Sorts the children of a table, a row group or a row: the parts that
 * belong there stay, cells outside a row go into anonymous rows, and any
 * other content (whitespace dropped) into anonymous cells, one for each
 * run.
 */
static int
box_table_children(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct layout_box *next;
	struct layout_box *row;
	struct layout_box *cell;
	int display;
	int is_row;
	int whitespace;
	int error;

	/* Takes the children off, and puts each back where it belongs. */
	is_row = 0;
	if (box->style->display == CSS_DISPLAY_TABLE_ROW)
		is_row = 1;
	child = box->first_child;
	box->first_child = NULL;
	box->last_child = NULL;
	row = NULL;
	cell = NULL;
	while (child != NULL) {
		next = child->next;
		child->next = NULL;
		display = child->style->display;
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK)
			display = CSS_DISPLAY_INLINE;

		/* A box out of the flow stays as it is (a float is not a part of a table: it goes into a cell). */
		if (child->out_of_flow) {
			box_append(box, child);
			child = next;
			continue;
		}

		/* A row, a row group or a caption stays in a table or a row group; so does a cell in a row. */
		if (!is_row && (display == CSS_DISPLAY_TABLE_ROW || display == CSS_DISPLAY_TABLE_CAPTION || display == CSS_DISPLAY_TABLE_ROW_GROUP)) {
			box_append(box, child);
			row = NULL;
			cell = NULL;
			child = next;
			continue;
		}

		/* A cell stays in a row. */
		if (is_row && display == CSS_DISPLAY_TABLE_CELL) {
			box_append(box, child);
			cell = NULL;
			child = next;
			continue;
		}

		/* Whitespace between the parts goes, preserved or not. */
		whitespace = box_is_blank(child);
		if (whitespace && cell == NULL) {
			child = next;
			continue;
		}

		/* Outside a row, the rest goes into an anonymous row. */
		if (!is_row && row == NULL) {
			row = box_anonymous_of(tree, box, CSS_DISPLAY_TABLE_ROW);
			if (row == NULL)
				return ENOMEM;
			box_append(box, row);
			cell = NULL;
		}

		/* A cell outside a row joins the anonymous row. */
		if (display == CSS_DISPLAY_TABLE_CELL) {
			box_append(row, child);
			cell = NULL;
			child = next;
			continue;
		}

		/* Other content goes into an anonymous cell. */
		if (cell == NULL) {
			if (is_row) {
				cell = box_anonymous_of(tree, box, CSS_DISPLAY_TABLE_CELL);
				if (cell == NULL)
					return ENOMEM;
				box_append(box, cell);
			} else {
				cell = box_anonymous_of(tree, row, CSS_DISPLAY_TABLE_CELL);
				if (cell == NULL)
					return ENOMEM;
				box_append(row, cell);
			}
		}

		/* The content joins the cell. */
		box_append(cell, child);
		child = next;
	}

	/* The anonymous cells and rows made here need the fix-ups of any box. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->node != NULL)
			continue;
		error = box_fix_children(tree, child);
		if (error != 0)
			return error;
	}

	/* Succeeded: the children are sorted. */
	return 0;
}

/* Wraps each run of rows, row groups and cells among a box's children (whitespace between them included) in an anonymous table. */
static int
box_wrap_tables(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct layout_box *next;
	struct layout_box *scan;
	struct layout_box *table;
	int table_display;
	int part;
	int more_part;
	int any;
	int whitespace;
	int error;

	/* Nothing to do without table parts. */
	any = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		part = box_is_table_part(child);
		if (part)
			any = 1;
	}

	/* None: the children stay as they are. */
	if (!any)
		return 0;

	/* An inline parent wraps runs in an anonymous inline-table; a block parent wraps them in a block table. */
	table_display = CSS_DISPLAY_TABLE;
	if (box->kind == LAYOUT_INLINE)
		table_display = CSS_DISPLAY_INLINE_TABLE;

	/* Takes the children off, and puts the runs of parts into tables. */
	child = box->first_child;
	box->first_child = NULL;
	box->last_child = NULL;
	table = NULL;
	while (child != NULL) {
		next = child->next;
		child->next = NULL;
		part = box_is_table_part(child);
		whitespace = box_is_whitespace(child);

		/* Whitespace between two table parts stays in the run; what follows the last one does too in an inline parent, and stays outside in a block. */
		more_part = 0;
		if (!part && whitespace && table != NULL && box->kind == LAYOUT_INLINE) {
			more_part = 1;
		} else if (!part && whitespace && table != NULL) {
			for (scan = next; scan != NULL; scan = scan->next) {
				if (!box_is_whitespace(scan)) {
					more_part = box_is_table_part(scan);
					break;
				}
			}
		}

		/* A part starts or continues a table, and so does the whitespace that stays in the run. */
		if (part || more_part) {
			if (table == NULL) {
				table = box_anonymous_of(tree, box, table_display);
				if (table == NULL)
					return ENOMEM;
				if (table_display == CSS_DISPLAY_INLINE_TABLE)
					table->atomic = 1;
				box_append(box, table);
			}

			/* The child joins the table. */
			box_append(table, child);
			child = next;
			continue;
		}

		/* Anything else ends the run. */
		table = NULL;
		box_append(box, child);
		child = next;
	}

	/* The anonymous tables need their own fix-ups. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->node != NULL || child->style->display != table_display)
			continue;
		error = box_fix_children(tree, child);
		if (error != 0)
			return error;
	}

	/* Succeeded: the runs are tables. */
	return 0;
}

/* Records a column element (or a column group's columns) of a table for its layout. */
static int
box_table_column(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *style,
	struct layout_box *parent)
{
	struct css_style *own;
	struct dom_node *child;
	int count;
	int error;

	/* Only a table's own columns count. */
	if (parent == NULL || (parent->style->display != CSS_DISPLAY_TABLE && parent->style->display != CSS_DISPLAY_INLINE_TABLE))
		return 0;

	/* A column, or a group of no columns of its own. */
	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_COLGROUP))
		return box_table_column_add(tree, parent, style, NULL, layout_table_span(element, "span", 1, LAYOUT_TABLE_SPAN_MAX));
	own = malloc(sizeof(*own));
	if (own == NULL)
		return ENOMEM;
	count = 0;
	error = 0;
	for (child = element->node.first_child; child != NULL && error == 0; child = child->next) {
		if (child->type != DOM_ELEMENT || !dom_element_is(child, DOM_NS_HTML, DOM_TAG_COL))
			continue;
		error = css_engine_compute(css, (struct dom_element *)child, style, own);
		if (error != 0 || own->display != CSS_DISPLAY_TABLE_COLUMN)
			continue;
		error = box_table_column_add(tree, parent, own, &style->width, layout_table_span((struct dom_element *)child, "span", 1, LAYOUT_TABLE_SPAN_MAX));
		count++;
	}
	free(own);
	if (error == 0 && count == 0)
		error = box_table_column_add(tree, parent, style, NULL, layout_table_span(element, "span", 1, LAYOUT_TABLE_SPAN_MAX));
	return error;
}

/* Appends a column element (in a column group of a width, or none) to a table's. */
static int
box_table_column_add(
	struct layout_tree *tree,
	struct layout_box *table,
	const struct css_style *style,
	const struct css_length *group,
	int span)
{
	struct layout_table_columns *columns;
	struct layout_table_column *items;

	columns = table->table_columns;
	if (columns == NULL) {
		columns = wb_arena_zalloc(&tree->arena, sizeof(*columns));
		if (columns == NULL)
			return ENOMEM;
		table->table_columns = columns;
	}
	if (columns->columns >= LAYOUT_TABLE_SPAN_MAX)
		return 0;
	if (columns->count == columns->room) {
		items = wb_arena_alloc(&tree->arena, (columns->room == 0 ? 4U : columns->room * 2U) * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		if (columns->count != 0)
			memcpy(items, columns->items, columns->count * sizeof(*items));
		columns->items = items;
		columns->room = columns->room == 0 ? 4U : columns->room * 2U;
	}
	columns->items[columns->count].width = style->width;

	/* Only a min-width in pixels counts: a percentage has nothing to be a share of. */
	columns->items[columns->count].least = 0;
	if (style->min_width.unit == CSS_UNIT_PX)
		columns->items[columns->count].least = layout_from_px(style->min_width.value);

	/* The width of the group around it. */
	memset(&columns->items[columns->count].group, 0, sizeof(columns->items[columns->count].group));
	columns->items[columns->count].group.unit = CSS_UNIT_AUTO;
	if (group != NULL)
		columns->items[columns->count].group = *group;
	columns->items[columns->count].first = columns->columns;
	columns->items[columns->count].span = span;
	columns->count++;
	columns->columns += span;
	return 0;
}

/* Tells whether a box is a row, a row group or a cell in the flow (a part a table must hold). */
static int
box_is_table_part(
	const struct layout_box *box)
{
	/* Boxes out of the flow, floats and what is not a block (text carries its parent's style) are not parts. */
	if (box->out_of_flow || box->floating != CSS_FLOAT_NONE)
		return 0;
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;

	/* The three displays. */
	if (box->style->display == CSS_DISPLAY_TABLE_ROW)
		return 1;
	if (box->style->display == CSS_DISPLAY_TABLE_ROW_GROUP)
		return 1;
	if (box->style->display == CSS_DISPLAY_TABLE_CELL)
		return 1;
	if (box->style->display == CSS_DISPLAY_TABLE_CAPTION)
		return 1;

	/* Anything else. */
	return 0;
}

/* Makes an anonymous table box of a display, with the inherited properties of the box it goes in. */
static struct layout_box *
box_anonymous_of(
	struct layout_tree *tree,
	const struct layout_box *parent,
	int display)
{
	struct css_style style;

	/* The anonymous style, of the display. */
	box_anonymous_style(parent->style, &style);
	style.display = display;
	style.vertical_align = parent->style->vertical_align;

	/* The box. */
	return box_new(tree, LAYOUT_ANONYMOUS_BLOCK, NULL, &style, box_writable(&style, NULL, parent, 0, 0, CSS_FLOAT_NONE, 0));
}

/* Makes the style of an anonymous block: the parent's inherited properties, initial values otherwise. */
static void
box_anonymous_style(
	const struct css_style *parent,
	struct css_style *style)
{
	/* The initial values, then what inherits. */
	css_initial_style(style);
	style->display = CSS_DISPLAY_BLOCK;
	style->color = parent->color;
	style->paint_color = parent->paint_color;
	style->font_size = parent->font_size;
	style->font_size_keyword = parent->font_size_keyword;
	style->font_weight = parent->font_weight;
	style->font_italic = parent->font_italic;
	style->font_style = parent->font_style;
	style->font_oblique = parent->font_oblique;
	style->font_adjust_metric = parent->font_adjust_metric;
	style->font_adjust = parent->font_adjust;
	style->font_palette = parent->font_palette;
	style->font_palette_name = parent->font_palette_name;
	style->generic_family = parent->generic_family;
	memcpy(style->families, parent->families, sizeof(style->families));
	style->family_count = parent->family_count;
	style->family_generics = parent->family_generics;
	memcpy(style->font_palettes, parent->font_palettes, sizeof(style->font_palettes));
	style->language = parent->language;
	style->line_height = parent->line_height;
	style->text_align = parent->text_align;
	style->text_align_last = parent->text_align_last;
	style->text_indent = parent->text_indent;
	style->letter_spacing = parent->letter_spacing;
	style->word_spacing = parent->word_spacing;
	style->tab_size = parent->tab_size;
	style->direction = parent->direction;
	style->writing_mode = parent->writing_mode;
	style->writing_sideways = parent->writing_sideways;
	style->text_orientation = parent->text_orientation;
	style->text_combine = parent->text_combine;
	style->border_spacing[0] = parent->border_spacing[0];
	style->border_spacing[1] = parent->border_spacing[1];
	style->border_collapse = parent->border_collapse;
	style->caption_side = parent->caption_side;
	style->ruby_position = parent->ruby_position;
	style->ruby_align = parent->ruby_align;
	style->ruby_overhang = parent->ruby_overhang;
	style->math_style = parent->math_style;
	style->math_depth = parent->math_depth;
	style->math_shift = parent->math_shift;
	style->text_emphasis_mark = parent->text_emphasis_mark;
	style->text_emphasis_open = parent->text_emphasis_open;
	style->text_emphasis_text = parent->text_emphasis_text;
	style->text_emphasis_color = parent->text_emphasis_color;
	style->text_emphasis_current_color = parent->text_emphasis_current_color;
	style->text_emphasis_under = parent->text_emphasis_under;
	style->text_emphasis_left = parent->text_emphasis_left;
	style->white_space = parent->white_space;
	style->text_wrap_style = parent->text_wrap_style;
	style->text_spacing_trim = parent->text_spacing_trim;
	style->text_box_edge = parent->text_box_edge;
	memcpy(&style->hints[CSS_HINT_TEXT_RENDERING], &parent->hints[CSS_HINT_TEXT_RENDERING], CSS_HINT_COUNT - CSS_HINT_TEXT_RENDERING);
	style->text_size_adjust = parent->text_size_adjust;
	style->text_transform = parent->text_transform;
	style->word_break = parent->word_break;
	style->line_break = parent->line_break;
	style->hyphens = parent->hyphens;
	style->overflow_wrap = parent->overflow_wrap;
	style->cursor = parent->cursor;
	style->pointer_events = parent->pointer_events;
	style->user_select = parent->user_select;
	style->inert = parent->inert;
	style->image_rendering = parent->image_rendering;
	style->color_scheme = parent->color_scheme;
	style->scheme_dark = parent->scheme_dark;
	style->orphans = parent->orphans;
	style->widows = parent->widows;
	style->orphans_target = parent->orphans_target;
	style->widows_target = parent->widows_target;
	style->visibility = parent->visibility;
	style->list_style = parent->list_style;
	style->list_style_text = parent->list_style_text;
	style->list_style_inside = parent->list_style_inside;
	style->quotes = parent->quotes;
	style->text_decoration_skip_ink = parent->text_decoration_skip_ink;
	style->underline = parent->underline;
}

/*
 * Finds the box that carries a list item's marker: the item itself when its
 * children are inline, otherwise the first of its blocks (anonymous or not)
 * with lines, as long as that block is not a list item itself.
 */
static struct layout_box *
box_marker_target(
	struct layout_box *item)
{
	struct layout_box *box;
	struct layout_box *child;

	/* The marker goes on the first line of the item: its own when its children are inline, otherwise that of its first block. */
	box = item;
	while (!box->children_inline && box->first_child != NULL) {
		/* Skips leading list-item pseudo-elements, floats and out-of-flow boxes so they do not hide the host item's own marker. */
		child = box->first_child;
		while (child != NULL &&
		       ((child->pseudo != CSS_PSEUDO_ELEMENT_NONE &&
			 child->style->display == CSS_DISPLAY_LIST_ITEM) ||
			child->out_of_flow ||
			child->floating != CSS_FLOAT_NONE))
			child = child->next;

		/* Stops when no in-flow non-pseudo child remains to carry the marker. */
		if (child == NULL)
			break;

		/* A nested list item, table, flex, grid, control, replaced, button, fieldset or relative/sticky box keeps the outer marker on the outer list item. */
		if (child->style->display == CSS_DISPLAY_LIST_ITEM ||
		    child->style->display == CSS_DISPLAY_TABLE ||
		    child->style->display == CSS_DISPLAY_INLINE_TABLE ||
		    child->style->display == CSS_DISPLAY_FLEX ||
		    child->style->display == CSS_DISPLAY_INLINE_FLEX ||
		    child->style->display == CSS_DISPLAY_GRID ||
		    child->style->display == CSS_DISPLAY_INLINE_GRID ||
		    child->control != DOM_CONTROL_NONE ||
		    child->replaced ||
		    child->style->position == CSS_POSITION_RELATIVE ||
		    child->style->position == CSS_POSITION_STICKY)
			break;
		if (child->node_element &&
		    ((const struct dom_element *)child->node)->ns == DOM_NS_HTML &&
		    (((const struct dom_element *)child->node)->tag == DOM_TAG_BUTTON ||
		     ((const struct dom_element *)child->node)->tag == DOM_TAG_FIELDSET))
			break;

		/* A block that clips what it holds would clip away a marker, which stands outside it. */
		if (child->style->overflow_x != CSS_OVERFLOW_VISIBLE ||
		    child->style->overflow_y != CSS_OVERFLOW_VISIBLE ||
		    (layout_containment(child) & 4U) != 0)
			break;

		/* The marker moves one block down. */
		box = child;
	}

	/* A box that ends up without lines cannot show the marker; the item keeps it. */
	if (!box->children_inline)
		box = item;
	return box;
}

/*
 * Tells whether a list item shows a marker: by what ::marker's content gives
 * when a rule gives it, else by its list style.
 */
int
layout_has_marker(
	const struct layout_box *box)
{
	if (box->marker_content != NULL)
		return box->marker_content->length != 0 || box->marker_content->url != NULL;
	return box->style->list_style != CSS_LIST_NONE;
}

/*
 * Takes away the marker a box taken from the previous tree carries for a list item that was above it: the item the box
 * goes under gives it one again when it still holds its first line.
 */
static void
box_marker_drop(
	struct layout_box *box)
{
	struct layout_box *target;

	/* A list item's marker is its own, wherever it is in the item. */
	if (box->style->display == CSS_DISPLAY_LIST_ITEM)
		return;
	target = box_marker_target(box);
	if (target->marker_length == 0)
		return;

	/* The marker, and the layouts it was in. */
	target->marker_length = 0;
	box_marker_changed(target, box);
}

/* Has the box whose marker changed laid out and measured again, with the boxes above it up to top. */
static void
box_marker_changed(
	struct layout_box *target,
	struct layout_box *top)
{
	struct layout_box *box;

	/* What was kept of each. */
	for (box = target; box != NULL; box = box->parent) {
		box->reuse_recorded = 0;
		layout_forget_widths(box);
		layout_memo_clear(box);
		if (box == top)
			break;
	}
}

/*
 * Gives a list item its marker: a bullet, or its number and what ends it, or its string, or its picture.  A marker that
 * is as it was keeps its characters where they are.  Returns 0, or ENOMEM.
 */
static int
box_marker(
	struct layout_tree *tree,
	struct layout_box *item,
	int number)
{
	static const uint16_t bullet[1] = { BOX_BULLET_DISC };
	struct wb_units text;
	struct layout_box *box;
	uint16_t *units;
	int picture;
	int error;

	/* The box whose first line carries the marker. */
	box = box_marker_target(item);

	/* Its characters, by the item's list style. */
	wb_units_init(&text);
	error = box_marker_text(item, number, &text, &box->marker_tight);
	box_marker_visual(&text);
	if (error == 0 && text.length != 0 &&
	    (text.length != box->marker_length || memcmp(text.data, box->marker, text.length * sizeof(uint16_t)) != 0)) {
		units = wb_arena_alloc(&tree->arena, text.length * sizeof(uint16_t));
		if (units != NULL)
			memcpy(units, text.data, text.length * sizeof(uint16_t));
		else
			error = ENOMEM;
		box->marker = units;
	}
	box->marker_length = error == 0 ? text.length : 0;
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* A picture that can be had stands for them; an item of no type shows it too, held in one character's place. */
	box->marker_image = NULL;
	box->marker_gradient = NULL;
	box->marker_picture_width = 0;
	box->marker_picture_height = 0;
	picture = box_marker_picture(tree, item, &box->marker_image, &box->marker_gradient, &box->marker_picture_width, &box->marker_picture_height);
	if (picture && box->marker_length == 0) {
		box->marker = bullet;
		box->marker_length = 1;
	}

	/* Succeeded: the box carries the marker. */
	return 0;
}

/*
 * Finds the picture a list item's marker shows: its list-style-image, when it
 * is a gradient or an image that has been had (the type shows while it loads
 * and when it fails).  A picture with no size of its own is 1em square.
 * Returns 1 and fills the picture and its size, or 0.
 */
static int
box_marker_picture(
	struct layout_tree *tree,
	const struct layout_box *item,
	const struct img_bitmap **image,
	const struct css_gradient **gradient,
	layout_unit *width,
	layout_unit *height)
{
	const struct css_style *style;
	const struct img_bitmap *bitmap;
	const struct css_gradient *ramp;
	const struct vm_string *url;
	struct text_font font;
	layout_unit em;
	float scale;
	float density;
	float resolution;
	int own_width;
	int own_height;

	/* The picture of ::marker's content, else of the item's list style; no picture is the usual case. */
	style = item->style;
	url = style->list_style_image;
	ramp = style->list_style_gradient;
	resolution = style->list_style_density;
	if (item->marker_content != NULL) {
		url = item->marker_content->url;
		ramp = NULL;
		resolution = item->marker_content->density;
	}
	if (url == NULL && ramp == NULL)
		return 0;
	layout_font_of(tree, item->marker_style != NULL ? item->marker_style : style, &font);
	em = layout_from_px(font.size);

	/* A gradient is drawn at 1em square. */
	if (ramp != NULL) {
		*gradient = ramp;
		*width = em;
		*height = em;
		return 1;
	}

	/* The image, once its size is known (its pixels may come later, as a background's do). */
	if (tree->url_lookup == NULL)
		return 0;
	bitmap = tree->url_lookup(tree->image_context, tree->document, url);
	if (bitmap == NULL || bitmap->width <= 0 || bitmap->height <= 0)
		return 0;
	*image = bitmap;

	/* A vector picture with no size of its own (only a ratio, or nothing, or one side) takes 1em, as one of no size does. */
	if (bitmap->no_ratio || bitmap->view_ratio > 0.0f) {
		*width = em;
		*height = em;
		return 1;
	}

	/* Its own size in CSS pixels: image-set()'s resolution and the zoom apply. */
	own_width = bitmap->has_natural ? bitmap->natural_width : bitmap->width;
	own_height = bitmap->has_natural ? bitmap->natural_height : bitmap->height;
	if (own_width <= 0 || own_height <= 0)
		return 0;
	density = resolution > 0.0f ? resolution : 1.0f;
	scale = style->zoom_eff / density;
	*width = layout_from_px((float)own_width * scale);
	*height = layout_from_px((float)own_height * scale);
	return 1;
}

/*
 * Writes the characters of a list item's marker: a bullet, its number with what ends it, or its string (nothing for no
 * marker).  *tight tells that no space follows them.  Returns 0, or ENOMEM.
 */
static int
box_marker_text(
	const struct layout_box *item,
	int number,
	struct wb_units *text,
	int *tight)
{
	const struct css_style *style;
	size_t index;
	size_t length;
	uint32_t suffix;
	int counter_style;
	int rtl;
	int error;

	/* The bullets are one character, and a string is as it is written. */
	style = item->style;
	*tight = 0;
	error = 0;
	rtl = style->direction == CSS_DIRECTION_RTL && item->physical_style == NULL && style->writing_mode == CSS_WRITING_HORIZONTAL_TB;

	/* ::marker's content: its characters are all, and no space follows them (one follows a picture that stands with one). */
	if (item->marker_content != NULL) {
		*tight = item->marker_content->url == NULL || !item->marker_content->spaced;
		if (item->marker_content->length == 0)
			return 0;
		error = wb_units_append(text, item->marker_content->text, item->marker_content->length);

		/* The spaces that end them are beside the content of a right-to-left item too. */
		length = text->length;
		while (error == 0 && rtl && length > 0 && text->data[length - 1U] == 0x20U)
			length--;
		if (error == 0 && length != 0 && length != text->length) {
			memmove(&text->data[text->length - length], text->data, length * sizeof(text->data[0]));
			for (index = 0; index < text->length - length; index++)
				text->data[index] = 0x20U;
		}
		return error;
	}

	switch (style->list_style) {
	case CSS_LIST_DISC:
		return wb_units_append_code_point(text, BOX_BULLET_DISC);
	case CSS_LIST_CIRCLE:
		return wb_units_append_code_point(text, BOX_BULLET_CIRCLE);
	case CSS_LIST_SQUARE:
		return wb_units_append_code_point(text, BOX_BULLET_SQUARE);
	case CSS_LIST_DISCLOSURE_CLOSED:
		return wb_units_append_code_point(text, BOX_DISCLOSURE_CLOSED);
	case CSS_LIST_DISCLOSURE_OPEN:
		return wb_units_append_code_point(text, BOX_DISCLOSURE_OPEN);
	case CSS_LIST_STRING:
		*tight = 1;

		/* The spaces that end it are beside the content of a right-to-left item too. */
		length = style->list_style_text->length;
		while (rtl && length > 0 && vm_string_at(style->list_style_text, length - 1U) == 0x20U)
			length--;
		for (index = length; error == 0 && index < style->list_style_text->length; index++)
			error = wb_units_append_code_point(text, 0x20U);
		for (index = 0; error == 0 && index < length; index++)
			error = wb_units_append_code_point(text, vm_string_at(style->list_style_text, index));
		return error;
	case CSS_LIST_NONE:
		return 0;
	default:
		break;
	}

	/* A number and the character that ends it (a style this engine has not is numbered in decimals). */
	counter_style = CSS_COUNTER_STYLE_DECIMAL;
	if (style->list_style >= CSS_LIST_NUMBERED)
		counter_style = css_counter_style_names[style->list_style - CSS_LIST_NUMBERED].style;
	suffix = box_counter_suffix(counter_style, tight);

	/* In a horizontal right-to-left list the marker is in its visual order: the period, the number, and a minus sign at the end. */
	if (rtl && !*tight) {
		error = wb_units_append_code_point(text, suffix);
		if (error != 0)
			return error;
		length = text->length;
		error = box_counter_format(text, number, counter_style);

		/* The minus sign goes behind the digits, whatever the style they are of. */
		if (error == 0 && text->length > length && text->data[length] == '-') {
			memmove(&text->data[length], &text->data[length + 1U], (text->length - length - 1U) * sizeof(text->data[0]));
			text->data[text->length - 1U] = '-';
		}
		return error;
	}

	/* The number and its end. */
	error = box_counter_format(text, number, counter_style);
	if (error == 0)
		error = wb_units_append_code_point(text, suffix);
	return error;
}

/*
 * Gives an inline list item its marker: a text box of the marker and a space
 * that starts the box's content, where an inline box's marker stands whatever
 * list-style-position says (CSS Lists 3).
 */
static int
box_inline_marker(
	struct layout_tree *tree,
	struct layout_box *box,
	int number)
{
	const struct css_style *style;
	struct layout_box *text_box;
	struct wb_units marker;
	uint16_t *units;
	size_t length;
	int pictured;
	int tight;
	int error;

	/* Only an inline-level list item that shows a marker, and holds content of its own. */
	if (!box->style->display_item || box->kind == LAYOUT_REPLACED)
		return 0;

	/* A picture marker is a picture's box and a space. */
	pictured = box_inline_marker_picture(tree, box);
	if (pictured < 0)
		return ENOMEM;

	/* No space follows the picture of a ::marker content that has none. */
	if (pictured && box->marker_content != NULL && !box->marker_content->spaced)
		return 0;
	wb_units_init(&marker);
	tight = 0;
	error = 0;
	if (!pictured)
		error = box_marker_text(box, number, &marker, &tight);
	if (error != 0 || (!pictured && marker.length == 0)) {
		wb_units_release(&marker);
		return error;
	}

	/* The marker's characters and the space after them, in the tree's arena. */
	if (!tight)
		error = wb_units_append_code_point(&marker, 0x20U);
	units = NULL;
	length = marker.length;
	if (error == 0)
		units = wb_arena_alloc(&tree->arena, length * sizeof(uint16_t));
	if (units != NULL)
		memcpy(units, marker.data, length * sizeof(uint16_t));
	wb_units_release(&marker);
	if (units == NULL)
		return ENOMEM;

	/* A text box in the ::marker rules' style, else the item's own. */
	style = box->style;
	if (box->marker_style != NULL)
		style = box->marker_style;
	text_box = box_new(tree, LAYOUT_TEXT, NULL, style, LAYOUT_WRITABLE_NO);
	if (text_box == NULL)
		return ENOMEM;
	text_box->text = units;
	text_box->text_length = length;

	/* It goes before what the box holds, after a picture. */
	text_box->parent = box;
	if (pictured) {
		text_box->next = box->first_child->next;
		box->first_child->next = text_box;
		if (box->last_child == box->first_child)
			box->last_child = text_box;
	} else {
		text_box->next = box->first_child;
		box->first_child = text_box;
		if (box->last_child == NULL)
			box->last_child = text_box;
	}

	/* A numbered one is remade with what comes before it: the box is not taken from this tree for the next one. */
	if (box->style->list_style == CSS_LIST_DECIMAL || box->style->list_style == CSS_LIST_NAMED || box->style->list_style >= CSS_LIST_NUMBERED)
		tree->ordered_content = 1;
	return 0;
}

/*
 * Gives an inline list item's picture marker its box, before what the item
 * holds: an image of list-style-image at its size.  A gradient is not drawn
 * here: the type shows.  Returns 1 when the box was made, 0 when the item
 * shows no picture, or -1 when memory ran out.
 */
static int
box_inline_marker_picture(
	struct layout_tree *tree,
	struct layout_box *box)
{
	const struct img_bitmap *image;
	const struct css_gradient *gradient;
	struct css_style made;
	struct layout_box *picture;
	layout_unit width;
	layout_unit height;
	int found;

	/* A picture that has been had. */
	image = NULL;
	gradient = NULL;
	found = box_marker_picture(tree, box, &image, &gradient, &width, &height);
	if (!found || image == NULL)
		return 0;

	/* An anonymous inline box of the picture's size. */
	box_anonymous_style(box->style, &made);
	made.display = CSS_DISPLAY_INLINE;
	made.zoom_eff = box->style->zoom_eff;
	box_transition_px(&made.width, width);
	box_transition_px(&made.height, height);
	picture = box_new(tree, LAYOUT_REPLACED, NULL, &made, box_writable(&made, NULL, box, 1, 0, CSS_FLOAT_NONE, 0));
	if (picture == NULL)
		return -1;
	picture->replaced = 1;
	picture->image = image;
	picture->image_density = 1.0f;

	/* It starts the item's content. */
	picture->parent = box;
	picture->next = box->first_child;
	box->first_child = picture;
	if (box->last_child == NULL)
		box->last_child = picture;
	return 1;
}

/*
 * Finds the element whose perspective a box is seen through: the element it is a child of (an anonymous box has no style of
 * its own to say), when its perspective is not none; NULL when there is none.
 */
static const struct layout_box *
box_perspective(
	const struct layout_box *box)
{
	const struct layout_box *up;

	/* The nearest element above. */
	for (up = box->parent; up != NULL; up = up->parent) {
		if (up->node_element)
			break;
	}

	/* A perspective does not apply to an inline box, which takes no transform. */
	if (up == NULL || up->kind == LAYOUT_INLINE || up->style->perspective.unit == CSS_UNIT_NONE)
		return NULL;

	/* Succeeded: the element the box is seen through. */
	return up;
}

/* The point of the document a viewer sees from: its perspective-origin in its border box. */
static void
box_eye(
	const struct layout_box *viewer,
	layout_unit *x,
	layout_unit *y)
{
	const struct css_length *origin;
	layout_unit border_width;
	layout_unit border_height;

	/* The border box the percentages are of. */
	border_width = viewer->border[CSS_LEFT] + viewer->padding[CSS_LEFT] + viewer->width + viewer->padding[CSS_RIGHT] + viewer->border[CSS_RIGHT];
	border_height = viewer->border[CSS_TOP] + viewer->padding[CSS_TOP] + viewer->height + viewer->padding[CSS_BOTTOM] + viewer->border[CSS_BOTTOM];

	/* The origin from its top left. */
	origin = viewer->style->perspective_origin;
	*x = viewer->x;
	*y = viewer->y;
	if (origin[0].unit == CSS_UNIT_PX)
		*x += layout_from_px(origin[0].value);
	else if (css_length_relative(&origin[0]))
		*x += layout_length_percent(border_width, &origin[0]);
	if (origin[1].unit == CSS_UNIT_PX)
		*y += layout_from_px(origin[1].value);
	else if (css_length_relative(&origin[1]))
		*y += layout_length_percent(border_height, &origin[1]);
}

/*
 * Puts into m the transforms of a box's chain from root down to it, each about
 * its origin and (seen nonzero) through its parent's perspective, in the
 * coordinates the layout would have without the moves of those transforms
 * (pixels, column-major), and into moved_x and moved_y the sum of the moves.
 */
static void
box_chain_matrix(
	const struct layout_box *box,
	const struct layout_box *root,
	int seen,
	double *m,
	double *moved_x,
	double *moved_y)
{
	const struct layout_box *chain[BOX_CHAIN_MAX];
	const struct layout_box *up;
	const struct layout_box *viewer;
	const struct css_matrix *offset;
	struct css_matrix flat;
	double own[16];
	double perspective[16];
	layout_unit offset_x;
	layout_unit offset_y;
	layout_unit width;
	layout_unit height;
	layout_unit x;
	layout_unit y;
	double from_x;
	double from_y;
	double distance;
	int transformed;
	int count;
	int index;

	/* The box, then the elements above it up to the root of its chain; those farther than the most kept count as flat. */
	count = 0;
	chain[count++] = box;
	for (up = box; up != root && count < BOX_CHAIN_MAX;) {
		up = layout_above(up);
		if (up == NULL)
			break;
		if (up->node_element)
			chain[count++] = up;
	}

	/* The identity. */
	for (index = 0; index < 16; index++)
		m[index] = index % 5 == 0 ? 1.0 : 0.0;
	*moved_x = 0.0;
	*moved_y = 0.0;

	/* From the root down, each on the right of what is above it. */
	while (count > 0) {
		up = chain[--count];

		/* Its parent's perspective, seen from the perspective-origin, before its own move. */
		viewer = NULL;
		if (seen)
			viewer = box_perspective(up);
		if (viewer != NULL) {
			box_eye(viewer, &x, &y);
			from_x = (double)layout_to_px(x) - *moved_x;
			from_y = (double)layout_to_px(y) - *moved_y;
			distance = (double)viewer->style->perspective.value;
			if (!(distance > 1.0))
				distance = 1.0;
			for (index = 0; index < 16; index++)
				perspective[index] = index % 5 == 0 ? 1.0 : 0.0;
			perspective[11] = -1.0 / distance;
			box_translate3d(m, from_x, from_y);
			box_multiply3d(m, perspective);
			box_translate3d(m, -from_x, -from_y);
		}

		/* Its own transform about its origin, the layout's move of it taken off. */
		transformed = box_transformed(up);
		if (!transformed)
			continue;
		box_transform_reference(up, &offset_x, &offset_y, &width, &height);
		offset = up->motion != NULL && up->motion->set ? &up->motion->matrix : NULL;
		css_transform_own_matrix3d(up->style, layout_to_px(width), layout_to_px(height), offset, own);
		css_transform_own_matrix_moved(up->style, layout_to_px(width), layout_to_px(height), offset, &flat);
		*moved_x += (double)layout_to_px(layout_from_px(flat.e));
		*moved_y += (double)layout_to_px(layout_from_px(flat.f));
		box_transform_origin(up, &x, &y);
		from_x = (double)layout_to_px(x) - *moved_x;
		from_y = (double)layout_to_px(y) - *moved_y;
		box_translate3d(m, from_x, from_y);
		box_multiply3d(m, own);
		box_translate3d(m, -from_x, -from_y);
	}
}

/* Multiplies a column-major 4x4 matrix by another on its right. */
static void
box_multiply3d(
	double *m,
	const double *right)
{
	double product[16];
	int column;
	int row;

	for (column = 0; column < 4; column++) {
		for (row = 0; row < 4; row++) {
			product[column * 4 + row] = m[row] * right[column * 4] + m[4 + row] * right[column * 4 + 1] +
			    m[8 + row] * right[column * 4 + 2] + m[12 + row] * right[column * 4 + 3];
		}
	}
	memcpy(m, product, sizeof(product));
}

/* Multiplies a column-major 4x4 matrix by a move in the plane on its right. */
static void
box_translate3d(
	double *m,
	double x,
	double y)
{
	int row;

	for (row = 0; row < 4; row++)
		m[12 + row] += m[row] * x + m[4 + row] * y;
}

/*
 * Which way the whole chain turns a box's front, as css_transform_facing does
 * for one transform: 1 towards the viewer, -1 away, and 0 when it leaves no
 * area.
 */
static int
box_chain_facing(
	const struct layout_box *box,
	const struct layout_box *root)
{
	double m[16];
	double moved_x;
	double moved_y;
	double plane;
	double depth;

	/* The matrix without the perspectives: the determinant in the plane and the one in depth. */
	box_chain_matrix(box, root, 0, m, &moved_x, &moved_y);
	plane = m[0] * m[5] - m[1] * m[4];
	depth = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);

	/* A quarter turn shows its edge, and neither side. */
	if (fabs(plane) < 1e-6 || depth == 0.0)
		return 0;

	/* The signs alike are the front. */
	if ((plane > 0.0) == (depth > 0.0))
		return 1;
	return -1;
}

/*
 * Fills the map in depth of a box, about the origin already in out: its own
 * transform in depth, or that of its chain from root down to it, seen through
 * the perspective of viewer (the box's parent's; NULL: none), put on the plane
 * of the box, and less the moves the layout already made (the translations in
 * the plane).  Reports whether the map is not the identity.
 */
static int
box_depth_map(
	const struct layout_box *box,
	const struct layout_box *root,
	const struct layout_box *viewer,
	struct layout_paint_map *out)
{
	double m[16];
	struct css_matrix flat;
	const struct css_matrix *offset;
	layout_unit offset_x;
	layout_unit offset_y;
	layout_unit ref_width;
	layout_unit ref_height;
	layout_unit eye_x;
	layout_unit eye_y;
	double moved_x;
	double moved_y;
	double from_x;
	double from_y;
	double distance;
	double k;
	int column;

	/* A chain: its matrix (the perspectives in it), taken about the box's origin before the moves. */
	if (root != box) {
		box_chain_matrix(box, root, 1, m, &moved_x, &moved_y);
		from_x = (double)layout_to_px(out->origin_x) - moved_x;
		from_y = (double)layout_to_px(out->origin_y) - moved_y;
		box_translate3d(m, from_x, from_y);
		for (column = 0; column < 4; column++) {
			m[column * 4 + 0] -= from_x * m[column * 4 + 3];
			m[column * 4 + 1] -= from_y * m[column * 4 + 3];
		}
	} else {
		/* The box's own transform in depth, and the translation in the plane the layout made of it (box_transform_offset). */
		box_transform_reference(box, &offset_x, &offset_y, &ref_width, &ref_height);
		offset = box->motion != NULL && box->motion->set ? &box->motion->matrix : NULL;
		css_transform_own_matrix3d(box->style, layout_to_px(ref_width), layout_to_px(ref_height), offset, m);
		css_transform_own_matrix_moved(box->style, layout_to_px(ref_width), layout_to_px(ref_height), offset, &flat);
		moved_x = (double)layout_to_px(layout_from_px(flat.e));
		moved_y = (double)layout_to_px(layout_from_px(flat.f));
	}

	/* The parent's perspective, seen from its perspective-origin in its border box (the chain's matrix has it). */
	if (root == box && viewer != NULL) {
		box_eye(viewer, &eye_x, &eye_y);

		/* The eye from the box's transform origin before its own move; a distance under 1px is taken as 1px. */
		from_x = (double)layout_to_px(eye_x - out->origin_x) + moved_x;
		from_y = (double)layout_to_px(eye_y - out->origin_y) + moved_y;
		distance = (double)viewer->style->perspective.value;
		if (!(distance > 1.0))
			distance = 1.0;

		/* translate(eye) perspective(distance) translate(-eye) on the left: it adds multiples of the z row to the x, y and w rows. */
		for (column = 0; column < 4; column++) {
			m[column * 4 + 0] -= from_x / distance * m[column * 4 + 2];
			m[column * 4 + 1] -= from_y / distance * m[column * 4 + 2];
			m[column * 4 + 3] -= m[column * 4 + 2] / distance;
		}
	}

	/* A box whose origin is at or behind the viewer is pressed to a point: nothing of it is drawn or hit. */
	k = m[15];
	if (!(k >= (double)LAYOUT_MAP_NEAR)) {
		out->a = 0.0f;
		out->b = 0.0f;
		out->c = 0.0f;
		out->d = 0.0f;
		out->e = 0.0f;
		out->f = 0.0f;
		out->g = 0.0f;
		out->h = 0.0f;
		return 1;
	}

	/* The map of the plane z = 0, taking off the move the layout made, with e and f in layout units and g and h for each. */
	out->g = (float)(m[3] / k / (double)LAYOUT_UNIT);
	out->h = (float)(m[7] / k / (double)LAYOUT_UNIT);
	out->a = (float)(m[0] / k - moved_x * m[3] / k);
	out->c = (float)(m[4] / k - moved_x * m[7] / k);
	out->e = (float)((m[12] / k - moved_x) * (double)LAYOUT_UNIT);
	out->b = (float)(m[1] / k - moved_y * m[3] / k);
	out->d = (float)(m[5] / k - moved_y * m[7] / k);
	out->f = (float)((m[13] / k - moved_y) * (double)LAYOUT_UNIT);

	/* A rounding of the move, with no division, is none: the map is then painted as a plain one is. */
	if (fabsf(out->g) < 1e-9f && fabsf(out->h) < 1e-9f) {
		out->g = 0.0f;
		out->h = 0.0f;
		if (fabsf(out->e) <= 0.5f && fabsf(out->f) <= 0.5f) {
			out->e = 0.0f;
			out->f = 0.0f;
		}
	}

	/* Succeeded: whether it maps anything. */
	if (out->g != 0.0f || out->h != 0.0f || out->e != 0.0f || out->f != 0.0f)
		return 1;
	return fabsf(out->a - 1.0f) >= 1e-5f || fabsf(out->d - 1.0f) >= 1e-5f || fabsf(out->b) >= 1e-5f || fabsf(out->c) >= 1e-5f;
}

/*
 * Computes the reference box for a CSS box's transform-origin and transform
 * percentages according to transform-box: content-box and fill-box use the
 * content box; border-box, stroke-box and view-box use the border box.
 */
static void
box_transform_reference(
	const struct layout_box *box,
	layout_unit *offset_x,
	layout_unit *offset_y,
	layout_unit *width,
	layout_unit *height)
{
	/* content-box and fill-box measure from the content box. */
	if (box->style->transform_box == CSS_TRANSFORM_BOX_CONTENT ||
	    box->style->transform_box == CSS_TRANSFORM_BOX_FILL) {
		*offset_x = box->border[CSS_LEFT] + box->padding[CSS_LEFT];
		*offset_y = box->border[CSS_TOP] + box->padding[CSS_TOP];
		*width = box->width;
		*height = box->height;
		return;
	}

	/* border-box, stroke-box, and view-box measure from the border box. */
	*offset_x = 0;
	*offset_y = 0;
	*width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	*height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
}

/*
 * Resolves the translation of a box's translate property and transform:
 * pixels, or a percentage of the box's transform reference box.  It moves the
 * box and its descendants as a relative offset does (rotation and skew are not
 * applied).
 */
static void
box_transform_offset(
	struct layout_box *box,
	layout_unit x,
	layout_unit y,
	layout_unit *dx,
	layout_unit *dy)
{
	struct css_matrix matrix;
	const struct css_matrix *offset;
	layout_unit offset_x;
	layout_unit offset_y;
	layout_unit ref_width;
	layout_unit ref_height;

	/* Only a block-level box or an atomic one is transformed. */
	if (box->kind != LAYOUT_BLOCK && !box->atomic && !box->replaced)
		return;
	if (box->style->transform_op_count == 0 && box->style->transform_own == 0 && box->motion == NULL)
		return;
	if (box->motion != NULL)
		layout_motion_place(box, x, y);

	/* Resolves the reference box according to transform-box. */
	box_transform_reference(box, &offset_x, &offset_y, &ref_width, &ref_height);

	/* The matrix's translation moves the box; the linear part acts about transform-origin, once the box has moved. */
	offset = box->motion != NULL && box->motion->set ? &box->motion->matrix : NULL;
	css_transform_own_matrix_moved(box->style, layout_to_px(ref_width), layout_to_px(ref_height), offset, &matrix);
	*dx += layout_from_px(matrix.e);
	*dy += layout_from_px(matrix.f);
}

/* Resolves a relatively positioned box's offsets: left (or minus right), top (or minus bottom); zero otherwise. */
static void
box_relative_offset(
	const struct layout_box *box,
	layout_unit *dx,
	layout_unit *dy)
{
	/* Its containing block is its parent. */
	box_relative_within(box, box->parent, dx, dy);
}

/*
 * Tells how far below its parent's content box's top the layout put the top of a block that the final pass has placed: less
 * the offsets that pass added to it (layout_absolute).
 */
layout_unit
layout_placed_top(
	const struct layout_box *box)
{
	layout_unit dx;
	layout_unit dy;

	box_relative_offset(box, &dx, &dy);
	return box->y - box->parent->abs_y - dy - box->transform_dy;
}

/* Tells how far a placed box is moved from where the flow put it: by its relative offsets, its transform's translation and its sticky move. */
void
layout_flow_shift(
	const struct layout_box *box,
	layout_unit *dx,
	layout_unit *dy)
{
	box_relative_offset(box, dx, dy);
	*dx += box->transform_dx + box->sticky_dx;
	*dy += box->transform_dy + box->sticky_dy;
}

/*
 * Moves the fragments and decorations of a block's lines by the offsets of their relatively positioned inline boxes, and
 * the replaced pieces by their transforms' translations too, and gives the replaced pieces their places.
 */
static void
box_inline_relative(
	struct layout_box *block)
{
	struct layout_line *line;
	layout_unit dx;
	layout_unit dy;
	layout_unit moved_x;
	layout_unit moved_y;
	layout_unit above;
	layout_unit below;
	size_t index;
	size_t at;

	/* Each fragment and decoration: the sum of its inline ancestors' offsets. */
	for (index = 0; index < block->line_count; index++) {
		line = &block->lines[index];
		line->reach_low = 0;
		line->reach_high = 0;
		for (at = 0; at < line->fragment_count; at++) {
			layout_inline_offset(line->fragments[at].box, block, &dx, &dy);

			/* A replaced piece moves by the translation of its transform too (across a vertical line and along it). */
			if (line->fragments[at].box->kind == LAYOUT_REPLACED) {
				moved_x = 0;
				moved_y = 0;
				box_transform_offset(line->fragments[at].box, line->fragments[at].box->x, line->fragments[at].box->y, &moved_x, &moved_y);
				line->fragments[at].box->transform_dx = moved_x;
				line->fragments[at].box->transform_dy = moved_y;

				/* The fragment's x runs along the line and its shift across it. */
				if (block->vertical_inline == 0) {
					dx += moved_x;
					dy += moved_y;
				} else if (block->vertical_inline == 2) {
					/* sideways-lr: the line runs up the page, its lines stacked to the right. */
					dx -= moved_y;
					dy += moved_x;
				} else {
					/* The other vertical modes: the line runs down the page, a shift goes to the left. */
					dx += moved_y;
					dy -= moved_x;
				}
			}
			line->fragments[at].x += dx;
			line->fragments[at].shift += dy;

			/* A replaced piece's box learns where its line now has it. */
			if (line->fragments[at].box->kind == LAYOUT_REPLACED)
				box_piece_place(block, line, &line->fragments[at]);

			/* The line's hit band widens to where its fragments are painted. */
			if (dy < line->relative_low)
				line->relative_low = dy;
			if (dy > line->relative_high)
				line->relative_high = dy;

			/* The line reaches as far as the fragment's content area (a replaced piece's margin box) does; an inline block is hit by its own box. */
			if (line->fragments[at].box->atomic)
				continue;
			above = line->baseline + line->fragments[at].shift - line->fragments[at].ascent;
			below = line->baseline + line->fragments[at].shift + line->fragments[at].descent - line->height;
			if (above < line->reach_low)
				line->reach_low = above;
			if (below > line->reach_high)
				line->reach_high = below;
		}
		for (at = 0; at < line->decoration_count; at++) {
			layout_inline_offset(line->decorations[at].box, block, &dx, &dy);
			line->decorations[at].x += dx;
			line->decorations[at].shift += dy;

			/* A decorated inline box's border box also takes its padding and border (a horizontal line only: a vertical one's boxes are not measured). */
			if (block->vertical_inline != 0)
				continue;
			above = line->baseline + line->decorations[at].shift - line->decorations[at].ascent -
			    line->decorations[at].box->padding[CSS_TOP] - line->decorations[at].box->border[CSS_TOP];
			below = line->baseline + line->decorations[at].shift + line->decorations[at].descent +
			    line->decorations[at].box->padding[CSS_BOTTOM] + line->decorations[at].box->border[CSS_BOTTOM] - line->height;
			if (above < line->reach_low)
				line->reach_low = above;
			if (below > line->reach_high)
				line->reach_high = below;
		}
	}
}

/*
 * Gives a replaced piece of a line its place (its border box's top left where its line paints it), and widens the
 * line's hit band to where the painting puts the piece when its transform scales, turns or skews it.
 */
static void
box_piece_place(
	const struct layout_box *block,
	struct layout_line *line,
	const struct layout_fragment *fragment)
{
	struct layout_paint_map map;
	struct layout_box *piece;
	layout_unit left;
	layout_unit top;
	layout_unit width;
	layout_unit height;
	layout_unit held_x;
	layout_unit held_y;
	layout_unit low;
	layout_unit high;
	layout_unit reach;
	float dx;
	float dy;
	float at;
	float seen_x;
	float seen_y;
	int mapped;
	int flat;
	int index;

	/* The piece's border box's size, and the place the box holds now. */
	piece = fragment->box;
	width = piece->border[CSS_LEFT] + piece->padding[CSS_LEFT] + piece->width + piece->padding[CSS_RIGHT] + piece->border[CSS_RIGHT];
	height = piece->border[CSS_TOP] + piece->padding[CSS_TOP] + piece->height + piece->padding[CSS_BOTTOM] + piece->border[CSS_BOTTOM];
	held_x = piece->x;
	held_y = piece->y;

	/* Its margin box's top left, as the line's writing mode puts it (list_line_fragment paints it there). */
	left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	if (block->vertical_inline == 2) {
		piece->x = left + line->y + line->baseline + fragment->shift - fragment->ascent;
		piece->y = top + block->height - line->left - fragment->x - fragment->width;
	} else if (block->vertical_inline != 0) {
		piece->x = left + line->y + line->height - line->baseline - fragment->shift + fragment->ascent -
		    piece->margin[CSS_LEFT] - width - piece->margin[CSS_RIGHT];
		piece->y = top + line->left + fragment->x;
	} else {
		piece->x = left + line->left + fragment->x;
		piece->y = top + line->y + line->baseline + fragment->shift - fragment->ascent;
	}

	/* The border box is inside the margins. */
	piece->x += piece->margin[CSS_LEFT];
	piece->y += piece->margin[CSS_TOP];

	/* Where the mapped corners lie across the line, past the line's own extent. */
	mapped = layout_paint_map_own(piece, &map);
	if (mapped) {
		low = 0;
		high = 0;
		flat = 0;
		if (map.e == 0.0f && map.f == 0.0f && map.g == 0.0f && map.h == 0.0f)
			flat = 1;
		for (index = 0; index < 4; index++) {
			dx = (float)(piece->x + ((index & 1) != 0 ? width : 0) - map.origin_x);
			dy = (float)(piece->y + ((index & 2) != 0 ? height : 0) - map.origin_y);

			/* A line lies across y when horizontal, across x when vertical. */
			if (!flat) {
				(void)layout_map_point(&map, (float)map.origin_x + dx, (float)map.origin_y + dy, &seen_x, &seen_y);
				if (block->vertical_inline != 0)
					at = seen_x - (float)(left + line->y);
				else
					at = seen_y - (float)(top + line->y);
			} else if (block->vertical_inline != 0) {
				at = (float)(map.origin_x - left - line->y) + map.a * dx + map.c * dy;
			} else {
				at = (float)(map.origin_y - top - line->y) + map.b * dx + map.d * dy;
			}

			/* How far before the line's start side and past its end side. */
			if (at < (float)low)
				low = (layout_unit)floorf(at);
			if (at - (float)line->height > (float)high)
				high = (layout_unit)ceilf(at) - line->height;
		}

		/* A vertical-rl or vertical-lr line keeps its band from its other side. */
		if (block->vertical_inline == 1) {
			reach = low;
			low = -high;
			high = -reach;
		}

		/* The line's hit band takes it in. */
		if (low < line->reach_low)
			line->reach_low = low;
		if (high > line->reach_high)
			line->reach_high = high;
	}

	/* An svg with the boxes of its foreignObject elements is placed as an inline block is (box_static_inline). */
	if (piece->svg_foreign) {
		piece->x = held_x;
		piece->y = held_y;
	}
}

/* Finds the containing block size and height definiteness used for relative inset percentages. */
static void
box_relative_basis(
	const struct layout_box *box,
	const struct layout_box *containing,
	layout_unit *width,
	layout_unit *height,
	int *definite)
{
	const struct layout_box *parent;
	int rel_height;

	/* Percentages are of the containing block's width, and of its height when definite. */
	*width = 0;
	*height = 0;
	*definite = 0;
	parent = containing;
	if (parent != NULL) {
		*width = parent->width;
		*height = parent->height;
		rel_height = css_length_relative(&parent->style->height);
		if (parent->style->height.unit == CSS_UNIT_PX || rel_height)
			*definite = 1;
		if (parent->parent != NULL && !parent->out_of_flow &&
		    (parent->parent->style->display == CSS_DISPLAY_FLEX ||
		     parent->parent->style->display == CSS_DISPLAY_INLINE_FLEX ||
		     parent->parent->style->display == CSS_DISPLAY_GRID ||
		     parent->parent->style->display == CSS_DISPLAY_INLINE_GRID))
			*definite = 1;
	}

	/* A grid item's containing block is its grid area. */
	if (box->grid_area_set && !box->out_of_flow && box->parent != NULL && box->parent == containing &&
	    (containing->style->display == CSS_DISPLAY_GRID || containing->style->display == CSS_DISPLAY_INLINE_GRID)) {
		*width = box->grid_area_width;
		*height = box->grid_area_height;
		*definite = 1;
	}
}

/* Resolves a relatively positioned box's offsets against a containing block; zero for another box. */
static void
box_relative_within(
	const struct layout_box *box,
	const struct layout_box *containing,
	layout_unit *dx,
	layout_unit *dy)
{
	const struct css_length *offset;
	layout_unit width;
	layout_unit height;
	int definite;

	/* Only a relative box moves. */
	*dx = 0;
	*dy = 0;
	if (box->style->position != CSS_POSITION_RELATIVE)
		return;

	/* Resolves the containing block's dimensions for percentage offsets. */
	box_relative_basis(box, containing, &width, &height, &definite);
	offset = box->style->offset;

	/* Horizontally: left wins over right. */
	if (offset[CSS_LEFT].unit == CSS_UNIT_PX) {
		*dx = layout_from_px(offset[CSS_LEFT].value);
	} else if (css_length_relative(&offset[CSS_LEFT])) {
		*dx = layout_length_percent(width, &offset[CSS_LEFT]);
	} else if (offset[CSS_RIGHT].unit == CSS_UNIT_PX) {
		*dx = -layout_from_px(offset[CSS_RIGHT].value);
	} else if (css_length_relative(&offset[CSS_RIGHT])) {
		*dx = -(layout_length_percent(width, &offset[CSS_RIGHT]));
	}

	/* Vertically: top wins over bottom (an indefinite percentage is auto). */
	if (offset[CSS_TOP].unit == CSS_UNIT_PX) {
		*dy = layout_from_px(offset[CSS_TOP].value);
	} else if (css_length_relative(&offset[CSS_TOP]) && definite) {
		*dy = layout_length_percent(height, &offset[CSS_TOP]);
	} else if (offset[CSS_BOTTOM].unit == CSS_UNIT_PX) {
		*dy = -layout_from_px(offset[CSS_BOTTOM].value);
	} else if (css_length_relative(&offset[CSS_BOTTOM]) && definite) {
		*dy = -(layout_length_percent(height, &offset[CSS_BOTTOM]));
	}
}

/* Records a relatively positioned box's resolved pixel insets against its containing block. */
static void
box_relative_insets(
	struct layout_box *box,
	const struct layout_box *containing)
{
	const struct css_length *offset;
	layout_unit width;
	layout_unit height;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;
	int definite;
	int has_left;
	int has_right;
	int has_top;
	int has_bottom;
	int rel;

	/* Only in-flow relatively positioned boxes resolve insets here. */
	if (box->out_of_flow || box->style->position != CSS_POSITION_RELATIVE)
		return;

	/* Resolves the containing block's dimensions for percentage insets. */
	box_relative_basis(box, containing, &width, &height, &definite);
	offset = box->style->offset;

	/* Resolves the horizontal insets (each specified side keeps its own pixel length). */
	has_left = 0;
	left = 0;
	rel = css_length_relative(&offset[CSS_LEFT]);
	if (offset[CSS_LEFT].unit == CSS_UNIT_PX) {
		left = layout_from_px(offset[CSS_LEFT].value);
		has_left = 1;
	} else if (rel) {
		left = layout_length_percent(width, &offset[CSS_LEFT]);
		has_left = 1;
	}
	has_right = 0;
	right = 0;
	rel = css_length_relative(&offset[CSS_RIGHT]);
	if (offset[CSS_RIGHT].unit == CSS_UNIT_PX) {
		right = layout_from_px(offset[CSS_RIGHT].value);
		has_right = 1;
	} else if (rel) {
		right = layout_length_percent(width, &offset[CSS_RIGHT]);
		has_right = 1;
	}
	if (has_left && has_right) {
		box->used_inset[CSS_LEFT] = left;
		box->used_inset[CSS_RIGHT] = right;
	} else if (has_left) {
		box->used_inset[CSS_LEFT] = left;
		box->used_inset[CSS_RIGHT] = -left;
	} else if (has_right) {
		box->used_inset[CSS_LEFT] = -right;
		box->used_inset[CSS_RIGHT] = right;
	} else {
		box->used_inset[CSS_LEFT] = 0;
		box->used_inset[CSS_RIGHT] = 0;
	}

	/* Resolves the vertical insets (percentages against an indefinite height behave as auto). */
	has_top = 0;
	top = 0;
	rel = css_length_relative(&offset[CSS_TOP]);
	if (offset[CSS_TOP].unit == CSS_UNIT_PX) {
		top = layout_from_px(offset[CSS_TOP].value);
		has_top = 1;
	} else if (rel && definite) {
		top = layout_length_percent(height, &offset[CSS_TOP]);
		has_top = 1;
	}
	has_bottom = 0;
	bottom = 0;
	rel = css_length_relative(&offset[CSS_BOTTOM]);
	if (offset[CSS_BOTTOM].unit == CSS_UNIT_PX) {
		bottom = layout_from_px(offset[CSS_BOTTOM].value);
		has_bottom = 1;
	} else if (rel && definite) {
		bottom = layout_length_percent(height, &offset[CSS_BOTTOM]);
		has_bottom = 1;
	}
	if (has_top && has_bottom) {
		box->used_inset[CSS_TOP] = top;
		box->used_inset[CSS_BOTTOM] = bottom;
	} else if (has_top) {
		box->used_inset[CSS_TOP] = top;
		box->used_inset[CSS_BOTTOM] = -top;
	} else if (has_bottom) {
		box->used_inset[CSS_TOP] = -bottom;
		box->used_inset[CSS_BOTTOM] = bottom;
	} else {
		box->used_inset[CSS_TOP] = 0;
		box->used_inset[CSS_BOTTOM] = 0;
	}

	/* Marks the resolved insets available for style queries. */
	box->used_inset_known = 1;
}

/*
 * Gives the boxes out of the flow inside a block's inline content their
 * static position (where they would have stood on their line), and makes
 * the floats and the inline blocks there absolute (they were placed
 * relative to the content box).  before is the last box of the content
 * walked so far.
 */
static void
box_static_inline(
	const struct layout_box *block,
	struct layout_box *box,
	layout_unit x,
	layout_unit y,
	struct box_static_walk *walk)
{
	struct layout_box *child;
	const struct layout_line *line;
	const struct layout_box *inside;
	const struct layout_box *inside_solid;
	layout_unit dx;
	layout_unit dy;

	/* The inline boxes are searched through; a box out of the flow or a float is not entered. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->static_x = x;
			child->static_y = y;
			child->static_x_from_right = 0;
			child->static_x_align = CSS_ALIGN_AUTO;
			child->static_y_align = CSS_ALIGN_AUTO;
			child->static_y_area_height = 0;
			child->static_y_safe = 0;
			/* Inside an inline box a position on no line takes its height from the struts (-1). */
			child->static_line_height = child->parent == block ? 0 : -1;
			if (block->style->direction == CSS_DIRECTION_RTL && block->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
				/* In a right to left block it would have started at the right edge. */
				child->static_x = x + block->width;
				child->static_x_from_right = 1;
			}

			/* A containing block a grid gave it moves with the content box too. */
			if (child->cb_set && !child->area_from_anchor) {
				child->cb_left += x;
				child->cb_right += x;
				child->cb_top += y;
				child->cb_bottom += y;
			}

			/* With no line it moves with the content its block aligned. */
			if (block->line_count == 0 && block->vertical_inline == 0)
				child->static_y += block->content_shift;

			/* After a forced break it is on a later line. */
			if (walk->breaks != 0 && block->line_count != 0) {
				line = &block->lines[walk->breaks < block->line_count ? walk->breaks : block->line_count - 1U];
				child->static_y = y + line->y;
				if (walk->breaks >= block->line_count)
					child->static_y += line->height;
			}

			/* On its line: after the content before it. */
			box_static_line(block, child, x, y, walk);
			continue;
		}

		/* A float or an inline block moves with the content box, and with the relatively positioned inline boxes around it. */
		if (child->floating != CSS_FLOAT_NONE || child->atomic || child->svg_foreign) {
			layout_inline_offset(child, block, &dx, &dy);
			layout_absolute(child, x + dx, y + dy);
			if (child->floating == CSS_FLOAT_NONE) {
				walk->before = child;
				walk->solid = child;
			}
			continue;
		}

		/* A forced break starts the next line. */
		if (child->kind == LAYOUT_LINE_BREAK)
			walk->breaks++;

		/* Records resolved insets for a relatively positioned inline box against its holding block. */
		if (child->kind == LAYOUT_INLINE && child->style->position == CSS_POSITION_RELATIVE)
			box_relative_insets(child, block);

		/* An inline box's content; the box itself is what comes before when it held some. */
		inside = walk->before;
		inside_solid = walk->solid;
		if (child->kind != LAYOUT_INLINE) {
			walk->before = child;
			if (!box_is_whitespace(child))
				walk->solid = child;
		}
		box_static_inline(block, child, x, y, walk);
		if (child->kind == LAYOUT_INLINE && walk->before != inside)
			walk->before = child;
		if (child->kind == LAYOUT_INLINE && walk->solid != inside_solid)
			walk->solid = child;
	}
}

/*
 * Moves the static position of a box out of the flow among a block's lines
 * to its line.  Along the line (from the line's left, which runs up a
 * sideways line) it goes after the last fragment of the content before it
 * (that content's own relative offsets taken out), or to the line's content
 * start when no content comes before it on the line.  In a right to left
 * block a box the bidirectional order sets at the right-to-left level stands
 * with its right side there instead: at the left of the content before it
 * (of the whole left-to-right run that content ends), or at the line's right
 * end when no content comes before it on the line.  Across, it goes to the
 * line's block start (the right edge in vertical-rl).
 */
static void
box_static_line(
	const struct layout_box *block,
	struct layout_box *child,
	layout_unit x,
	layout_unit y,
	struct box_static_walk *walk)
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	const struct layout_fragment *fragments;
	const struct layout_box *before;
	const struct layout_box *solid;
	const struct layout_box *owner;
	const struct layout_box *own_inline;
	const struct layout_box *mine;
	layout_unit along;
	layout_unit along_solid;
	layout_unit edge;
	layout_unit limit;
	layout_unit pos;
	layout_unit own_pos;
	layout_unit dx;
	layout_unit dy;
	size_t found;
	size_t found_solid;
	size_t first;
	size_t first_solid;
	size_t index;
	size_t at;
	size_t own_first;
	size_t own_last;
	size_t count;
	int depth;
	int after;
	int empty;
	int broke;
	int broke_solid;
	int inline_level;
	int hit;
	int rtl;
	int own_rtl;
	int own_hit;
	int mine_in_own;
	int within;
	int opened;
	int end;
	int bottom;

	rtl = block->style->direction == CSS_DIRECTION_RTL;
	inline_level = child->style->display == CSS_DISPLAY_INLINE || child->style->display == CSS_DISPLAY_INLINE_BLOCK ||
	    child->style->display == CSS_DISPLAY_INLINE_TABLE || child->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    child->style->display == CSS_DISPLAY_INLINE_GRID;

	/* No line at all: an inline-level box stands where the content of an empty first line would start. */
	if (block->line_count == 0) {
		if (!inline_level || block->vertical_inline != 0)
			return;
		pos = box_empty_line_start(block, 1, &end);
		child->static_x = x + pos;
		child->static_x_from_right = end;
		layout_inline_offset(child, block, &dx, &dy);
		child->static_x += dx;
		child->static_y += dy;
		return;
	}

	/*
	 * The line and the end of the last fragment that the content before it
	 * (or a box inside that) made; when that content made none (whitespace
	 * collapsed away), the last content before it that is not whitespace,
	 * unless that is a forced break.  first is the leftmost of those
	 * fragments on the line.
	 */
	before = walk->before;
	solid = walk->solid;
	if (solid == NULL || solid->kind == LAYOUT_LINE_BREAK)
		solid = before;
	found = SIZE_MAX;
	found_solid = SIZE_MAX;
	first = 0;
	first_solid = 0;
	along = 0;
	along_solid = 0;
	broke = 0;
	broke_solid = 0;
	mine = before;
	if (before != NULL && before->kind != LAYOUT_LINE_BREAK) {
		/*
		 * Its lines follow the ones of that content; a line of only other
		 * content after them ends the search (a line of a forced break alone
		 * holds no fragment).  A line that a forced break of that content
		 * ends (a <br> inside it, or a preserved line feed of its text) puts
		 * what follows on the next line, even when the line holds none of it.
		 */
		for (index = walk->line; index < block->line_count; index++) {
			line = &block->lines[index];
			hit = 0;
			for (at = 0; at < line->fragment_count; at++) {
				fragment = &line->fragments[at];
				owner = fragment->box;
				for (depth = 0; owner != NULL && owner != before && owner != solid && owner != block && depth < 64; depth++)
					owner = owner->parent;
				if (owner != before && owner != solid)
					continue;
				hit = 1;
				layout_inline_offset(fragment->box, block, &dx, &dy);
				edge = fragment->x - dx + fragment->width;
				if (owner == before) {
					if (found != index) {
						along = edge;
						first = at;
					} else if (edge > along) {
						along = edge;
					}
					found = index;
					broke = 0;
				} else {
					if (found_solid != index) {
						along_solid = edge;
						first_solid = at;
					} else if (edge > along_solid) {
						along_solid = edge;
					}
					found_solid = index;
					broke_solid = 0;
				}
			}
			owner = line->break_box;
			for (depth = 0; owner != NULL && owner != before && owner != solid && owner != block && depth < 64; depth++)
				owner = owner->parent;
			if (owner != NULL && owner == before) {
				hit = 1;
				found = index;
				broke = 1;
			} else if (owner != NULL && owner == solid) {
				hit = 1;
				found_solid = index;
				broke_solid = 1;
			}
			if (!hit && line->fragment_count != 0 && (found != SIZE_MAX || found_solid != SIZE_MAX))
				break;
		}
		if (found == SIZE_MAX) {
			found = found_solid;
			along = along_solid;
			first = first_solid;
			broke = broke_solid;
			mine = solid;
		}
		if (found != SIZE_MAX)
			walk->line = found;
	}

	/*
	 * An inline-level box after content that already overflowed a wrappable
	 * line has no room left on that line and begins on the next line.
	 */
	if (found != SIZE_MAX && !broke && inline_level &&
	    css_white_space_wraps(block->style->white_space)) {
		line = &block->lines[found];
		limit = block->vertical_inline == 0 ? block->width : block->height;
		if (!rtl && line->left - line->column_x + along > limit)
			broke = 1;
		else if (rtl && (line->left < line->column_x || (box_line_right(line, block, &edge) && edge > limit)))
			broke = 1;
	}

	/*
	 * After a forced break that ends that content's line it starts the next
	 * line (where the line's content starts, unless it was block-level), or,
	 * when no line follows, where the content of an empty next line would
	 * start (as its text-align places it).  A box that was block-level
	 * before it left the flow would otherwise have started a line of its own
	 * after that content: the next line's block start, at the content's
	 * start edge.  In a right to left block that start is its right end.
	 */
	after = 0;
	empty = 0;
	end = 0;
	pos = 0;
	if (found != SIZE_MAX && broke && found + 1U < block->line_count) {
		found++;
		along = 0;
		line = &block->lines[found];
		if (rtl) {
			end = 1;
			pos = block->vertical_inline == 0 ? line->column_x + block->width : block->height;
			if (inline_level && box_line_right(line, block, &edge))
				pos = line->left + edge;
		} else if (inline_level && line->fragment_count != 0) {
			along = line->fragments[0].x;
		}
	} else if (found != SIZE_MAX && (broke || !inline_level)) {
		after = 1;
		along = 0;
		empty = broke;
	}

	/*
	 * Nothing before it on a line: the start of the line the forced breaks
	 * before it begin, or, past the last line, the start of an empty line
	 * after it.
	 */
	if (found == SIZE_MAX && walk->breaks >= block->line_count) {
		found = block->line_count - 1U;
		after = 1;
		empty = 1;
	} else if (found == SIZE_MAX) {
		found = walk->breaks;
		line = &block->lines[found];
		if (rtl) {
			/* A paragraph's start is at the right-to-left level: the line's right end. */
			end = 1;
			if (box_line_right(line, block, &edge))
				along = edge;
			pos = line->left + along;
		} else if (line->fragment_count != 0) {
			along = line->fragments[0].x;
		}
	}
	line = &block->lines[found];
	if (empty)
		pos = line->column_x + box_empty_line_start(block, 0, &end);
	else if (!end)
		pos = line->left + along;

	/* Finds the nearest inline ancestor's direction, falling back to the block's direction. */
	own_inline = NULL;
	for (owner = child->parent, depth = 0;
	     owner != NULL && owner != block && depth < 64;
	     owner = owner->parent, depth++) {
		if (owner->kind == LAYOUT_INLINE) {
			own_inline = owner;
			break;
		}
	}
	own_rtl = rtl;
	if (own_inline != NULL) {
		own_rtl = 0;
		if (own_inline->style->direction == CSS_DIRECTION_RTL)
			own_rtl = 1;
	}

	/*
	 * When the nearest inline ancestor runs opposite to its block and holds
	 * the preceding content on this line, place the static position at that
	 * content's end edge in the inline ancestor's direction.
	 */
	fragments = line->fragments;
	count = line->fragment_count;
	own_hit = 0;
	own_pos = 0;
	own_first = 0;
	own_last = 0;
	if (inline_level && !after && !empty && !broke && !end &&
	    own_inline != NULL && own_rtl != rtl &&
	    mine != NULL && mine->kind != LAYOUT_LINE_BREAK && count != 0) {
		mine_in_own = box_static_within(mine, own_inline, block);
		if (mine_in_own) {
			/* Measures the far edge of the preceding content's fragments on this line. */
			for (at = 0; at < count; at++) {
				fragment = &fragments[at];
				within = box_static_within(fragment->box, mine, block);
				if (!within)
					continue;
				if (!own_hit)
					own_first = at;
				own_last = at;
				layout_inline_offset(fragment->box, block, &dx, &dy);
				if (own_rtl) {
					edge = line->left + fragment->x - dx;
					if (!own_hit || edge < own_pos) {
						own_pos = edge;
						own_hit = 1;
					}
				} else {
					edge = line->left + fragment->x - dx + fragment->width;
					if (!own_hit || edge > own_pos) {
						own_pos = edge;
						own_hit = 1;
					}
				}
			}

			/* Leaves a continuing opposite-direction bidi run inside the inline box at its interior boundary. */
			if (own_hit && own_rtl &&
			    fragments[own_last].level != 0 &&
			    (fragments[own_last].level & 1) == 0 &&
			    own_last + 1U < count &&
			    fragments[own_last + 1U].level != 0 &&
			    (fragments[own_last + 1U].level & 1) == 0) {
				within = box_static_within(fragments[own_last + 1U].box, own_inline, block);
				if (within)
					own_hit = 0;
			} else if (own_hit && !own_rtl &&
			    (fragments[own_first].level & 1) != 0 &&
			    own_first > 0 &&
			    (fragments[own_first - 1U].level & 1) != 0) {
				within = box_static_within(fragments[own_first - 1U].box, own_inline, block);
				if (within)
					own_hit = 0;
			}
		}
	}

	/*
	 * After content in a right to left line put in the bidirectional order:
	 * at the left-to-right level when the content before it ends a
	 * left-to-right run that goes on after it (or ends the line, and what
	 * follows the line is left-to-right), else at the right-to-left level.
	 */
	if (!inline_level) {
		/* A box that was block-level starts at the content's start edge, whatever the alignment. */
		end = rtl;
		pos = line->column_x;
		if (rtl)
			pos += block->vertical_inline == 0 ? block->width : block->height;
	} else if (own_hit) {
		pos = own_pos;
		end = own_rtl;
	} else if (rtl && !end && count != 0 && fragments[0].level != 0 && first < count) {
		at = first;
		if ((fragments[at].level & 1) == 0) {
			while (at + 1U < count && (fragments[at + 1U].level & 1) == 0 && box_static_within(fragments[at + 1U].box, mine, block))
				at++;
		}
		index = first;
		while (index > 0 && (fragments[index].level & 1) == 0 && (fragments[index - 1U].level & 1) == 0)
			index--;
		if ((fragments[at].level & 1) != 0)
			end = 1;
		else if (at + 1U < count && (fragments[at + 1U].level & 1) == 0)
			end = 0;
		else
			end = index != 0 || line->after_level != 2;
		fragment = end ? &fragments[index] : &fragments[at];
		layout_inline_offset(fragment->box, block, &dx, &dy);
		pos = line->left + fragment->x - dx + (end ? 0 : fragment->width);
	} else if (rtl && !end && count != 0 && block->vertical_inline == 0) {
		/* A line left in its order keeps the right edge. */
		pos = line->column_x + block->width;
		end = 1;
	}

	/*
	 * The margin, border and padding at the start of the inline boxes opened around it since that content come before it:
	 * on the line, or on the next one when what follows them went there.
	 */
	for (index = found; inline_level && !after && end == rtl && index < block->line_count && index <= found + 1U; index++) {
		for (at = 0; at < block->lines[index].fragment_count; at++) {
			fragment = &block->lines[index].fragments[at];
			if (fragment->edge != 1 || fragment->box->style->direction != block->style->direction || !box_static_within(child, fragment->box, block))
				continue;

			/* A box open around that content has its start edge on the next line only as each line repeats it. */
			if (index != found && mine != NULL) {
				opened = box_static_within(mine, fragment->box, block);
				if (opened)
					continue;
			}
			layout_inline_offset(fragment->box, block, &dx, &dy);
			edge = block->lines[index].left + fragment->x - dx + (rtl ? 0 : fragment->width);
			if (line != &block->lines[index] || (rtl ? edge < pos : edge > pos))
				pos = edge;
			line = &block->lines[index];
		}
	}

	/* Across a horizontal line, down a vertical one and up a sideways one. */
	if (block->vertical_inline == 0) {
		child->static_x = x + pos;
		child->static_x_from_right = end;
		child->static_y = y + line->y + (after ? line->height : 0);

		/*
		 * The height the static position is aligned in: the line's, or the struts' (-1) for an empty line after a forced
		 * break with an inline box opened on it; outside one such a line has no height.
		 */
		if (empty) {
			opened = box_static_opened(child, block, walk->solid);
			child->static_line_height = opened ? -1 : 0;
		} else {
			child->static_line_height = line->height;
		}
	} else {
		child->static_x_from_right = 0;
		child->static_x = x + line->y;
		if (block->style->writing_mode == CSS_WRITING_VERTICAL_RL) {
			child->static_x += after ? 0 : line->height;
			child->static_x_from_right = 1;
		} else if (after) {
			child->static_x += line->height;
		}
		bottom = end;
		child->static_y = y + pos;
		if (block->vertical_inline == 2) {
			bottom = !end;
			child->static_y = y + block->height - pos;
		}
		if (bottom)
			child->static_y_align = CSS_ALIGN_END;
	}

	/* It moves with the relatively positioned inline boxes around it. */
	layout_inline_offset(child, block, &dx, &dy);
	child->static_x += dx;
	child->static_y += dy;
}

/*
 * Where the content of an empty line of a block would start along the line
 * (from the line's left): the block's text-align places it in the whole
 * inline size of its content box, and the first line's text-indent then
 * moves it in from the start edge.  Beside floats the room the line would
 * have between them takes the place of the whole size.  end says that the
 * place is the right end of what would stand there (the start of a
 * right-to-left line).
 */
static layout_unit
box_empty_line_start(
	const struct layout_box *block,
	int first,
	int *end)
{
	layout_unit size;
	layout_unit left;
	layout_unit pos;
	int align;
	int rtl;

	/* Start and end are the right and the left in a right-to-left block, as the lines align. */
	rtl = block->style->direction == CSS_DIRECTION_RTL;
	size = block->vertical_inline == 0 ? block->width : block->height;
	left = 0;
	if (block->empty_line_set && block->vertical_inline == 0) {
		left = block->empty_line_left;
		size = block->empty_line_room;
	}
	align = css_text_align_line(block->style, 1);
	if (align == CSS_TEXT_ALIGN_JUSTIFY)
		align = rtl ? CSS_TEXT_ALIGN_RIGHT : CSS_TEXT_ALIGN_LEFT;
	pos = left;
	if (align == CSS_TEXT_ALIGN_CENTER)
		pos = left + size / 2;
	else if (align == CSS_TEXT_ALIGN_RIGHT)
		pos = left + size;

	/* The first line's indent. */
	if (first)
		pos += rtl ? -layout_text_indent(block, 1) : layout_text_indent(block, 1);
	*end = rtl;
	return pos;
}

/* Whether a box is a given one or inside it, up to a block. */
static int
box_static_within(
	const struct layout_box *box,
	const struct layout_box *outer,
	const struct layout_box *block)
{
	int depth;

	for (depth = 0; box != NULL && box != block && depth < 64; depth++, box = box->parent) {
		if (box == outer)
			return 1;
	}
	return 0;
}

/* Whether an inline box around a box, up to a block, holds none of the content before it, collapsible whitespace left out. */
static int
box_static_opened(
	const struct layout_box *child,
	const struct layout_box *block,
	const struct layout_box *before)
{
	const struct layout_box *owner;
	int depth;
	int within;

	/* The inline boxes around the box, from the innermost. */
	owner = child->parent;
	for (depth = 0; owner != NULL && owner != block && depth < 64; depth++, owner = owner->parent) {
		if (owner->kind != LAYOUT_INLINE)
			continue;
		within = 0;
		if (before != NULL)
			within = box_static_within(before, owner, block);
		if (!within)
			return 1;
	}

	/* Every one of them was open before it. */
	return 0;
}

/*
 * The right end of a line's content: the furthest right a fragment of it
 * reaches, leaving out the block's list marker (which hangs outside the
 * content, or sits at its left).  0 when the line holds no such fragment.
 */
static int
box_line_right(
	const struct layout_line *line,
	const struct layout_box *block,
	layout_unit *right)
{
	const struct layout_fragment *fragment;
	size_t at;
	int found;

	found = 0;
	for (at = 0; at < line->fragment_count; at++) {
		fragment = &line->fragments[at];
		if (fragment->box == block && fragment->text == block->marker)
			continue;
		if (!found || fragment->x + fragment->width > *right)
			*right = fragment->x + fragment->width;
		found = 1;
	}
	return found;
}

/*
 * Sums the offsets of the relatively positioned inline boxes from a box up to
 * the block whose lines hold it, and the box's own offsets when it is an
 * inline replaced box in a horizontal line (a piece of its line, which no
 * block placement moves).
 */
void
layout_inline_offset(
	const struct layout_box *box,
	const struct layout_box *block,
	layout_unit *dx,
	layout_unit *dy)
{
	const struct layout_box *walk;
	layout_unit x;
	layout_unit y;
	int depth;
	int own;

	*dx = 0;
	*dy = 0;
	for (walk = box, depth = 0; walk != NULL && walk != block && depth < 64; walk = walk->parent, depth++) {
		own = walk == box && walk->kind == LAYOUT_REPLACED && block != NULL && block->vertical_inline == 0;
		if ((walk->kind != LAYOUT_INLINE && !own) || walk->split_part == 3)
			continue;
		box_relative_within(walk, block, &x, &y);
		*dx += x;
		*dy += y;
	}
}
