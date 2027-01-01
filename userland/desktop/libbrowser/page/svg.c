/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Inline SVG (ws074-p228): an <svg> element of an HTML page drawn into a
 * bitmap at its own size, which the layout then treats as a replaced
 * element's picture (as for an <img>).  The subset is what logos and icons
 * use: g, path (every command, arcs too), rect (rounded), circle, ellipse,
 * polygon and polyline filled; the viewBox with preserveAspectRatio; nested
 * <svg> and <symbol> (through <use>) as viewports of their own (x, y, width,
 * height, viewBox, overflow clip); transform lists; fill, fill-opacity,
 * opacity, fill-rule, stroke (its joins and caps, and in an image with no
 * sheet and no animation of its own its dashes) and display, from attributes
 * and the style attribute, inherited through g; linear and radial gradient
 * fills and strokes (href templates, units, transform, spread, stop-opacity)
 * and pattern fills and strokes (href templates, units, transform, viewBox;
 * the content clipped to the tile, styled where the pattern stands).
 * The root element's fill, stroke and color come from the page's CSS (which
 * also reads the root's attributes), and currentColor is the element's color.
 * Clip paths and masks are drawn.  The CSS filter functions of an element's
 * filter are applied to what it draws, on a layer of its own, before its clip
 * path, its mask and its opacity (svg-filter.c does the pixels); they are not
 * applied in a clip path's content, in a hit test or in a foreignObject's
 * cover, and the root's are the box's.  A url() filter is the <filter> element
 * it names, applied within its region (svg-filter-read.c reads it).  A mask's
 * content takes the luminance of its color as coverage (the alpha with
 * mask-type alpha).
 * Only an element with an outline of its own has a bounding box here: on a
 * group a mask's region in the units of the box is not applied, and a mask
 * whose content is in those units does not apply at all.  mask-type is taken
 * from CSS (style sheets, style attributes and presentation attributes).  The
 * style sheets' rules
 * reach the svg's descendants (their color, fill, stroke, opacity, display,
 * font-size, font-weight and a gradient stop's color and opacity); an element
 * drawn for a <use> is styled as the use's copy of it.
 *
 * <text> draws its characters (and those of its <tspan> and <a> children) as
 * the outlines of the page's fonts' glyphs, filled and stroked as a shape is:
 * from its x and y, moved by dx and dy, along the baseline by text-anchor, in
 * the font-size, font-weight and monospace or not of font-family it inherits
 * (the root's from the page's CSS).  dominant-baseline (inherited, and a
 * <tspan>'s auto is its parent's) and alignment-baseline (the element's own)
 * move the text along y; xml:space="preserve" on a <text> or <tspan> keeps
 * its spaces, with each newline and tab as one space (a <g>'s xml:space does
 * not reach it); the text of a CDATA section is drawn as any other.
 * Positions per character, rotate,
 * textLength, text on a path, the page's web fonts and shaping are
 * not done.  A hit test takes a character's cell (its advance by the font's
 * height), not its ink.
 *
 * A <foreignObject> draws nothing here: the HTML inside it is laid out and
 * painted as the page's own boxes are (layout/foreign.c).  A <switch> draws
 * only its first child whose conditional processing attributes hold.
 *
 * An element's opacity composites what it draws as a group, on a layer of its
 * own; past a few nested ones, or where nothing can overlap itself, it scales
 * the alpha of the paints instead.  Opacities of nested elements multiply.
 *
 * A <use> whose target holds it, or holds a <use> being drawn, draws
 * nothing.  A picture stops at limits on nesting, on the elements it visits and
 * on the layers it allocates; what was drawn by then is the picture.
 *
 * Shapes are filled by scanlines with SVG_SUBLINES sub-scanlines per row and
 * exact horizontal coverage, nonzero or even-odd.
 */

#include "base/stats.h"
#include "bind/internal.h"
#include "net/net.h"
#include "page/page.h"
#include "page/svg-filter-read.h"
#include "paint/blend.h"
#include "paint/layer-filter.h"
#include "svg/svg-conditions.h"
#include "svg/svg-filter.h"
#include "svg/svg-pathdata.h"
#include "vector/vec-flatten.h"
#include "vector/vec-path.h"
#include "vector/vec-stroke.h"
#include "xml/dom.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <truetype/truetype.h>

/* The largest side of the bitmap, in pixels (a larger viewBox is scaled down). */
#define SVG_SIDE_MAX		512

/*
 * The longest side, and the most pixels, of the bitmap of a picture drawn at the size it is shown at: one shown larger
 * is drawn smaller, keeping its ratio, and stretched where it is shown.  Drawing takes sixteen bytes a pixel, the bitmap four.
 */
#define SVG_SHOWN_SIDE_MAX	16384.0f
#define SVG_SHOWN_PIXELS_MAX	(4.0f * 1024.0f * 1024.0f)

/* The size of an svg without width, height and viewBox (CSS's default object size). */
#define SVG_DEFAULT_WIDTH	300.0f
#define SVG_DEFAULT_HEIGHT	150.0f

/* Sub-scanlines of one pixel row. */
#define SVG_SUBLINES		5

/* The largest size a text's font is selected at (a larger text's outlines are that font's scaled up). */
#define SVG_FONT_MAX		400.0f

/* The deepest element nesting drawn. */
#define SVG_DEPTH		64

/* How many line segments a curve is cut into, and the most points of one shape. */
#define SVG_CURVE_STEPS		24

/* How many line segments a glyph's curve is cut into. */
#define SVG_GLYPH_STEPS		8
#define SVG_POINTS_MAX		200000

/* Flags of a point added to a shape: it starts a subpath; it lies inside a flattened curve (no corner of the path). */
#define SVG_POINT_BEGIN		1
#define SVG_POINT_SMOOTH	2

/* The most nested <use> elements drawn, and the most clip paths and masks drawn at once. */
#define SVG_USE_DEPTH		16
#define SVG_CLIP_DEPTH		16

/* The most ancestors followed from one element when looking for a cycle. */
#define SVG_ANCESTORS_MAX	(SVG_DEPTH * 4)

/* The most elements one picture visits (children walked and <use> elements expanded). */
#define SVG_VISITS_MAX		(1UL << 18)

/* The most pixels of layers one picture allocates, summed over all of them. */
#define SVG_LAYER_PIXELS_MAX	(1UL << 28)

/* The share of them filters may take the picture's layers up to, which keeps the rest for clips (one with no layers left draws nothing). */
#define SVG_FILTER_PIXELS_MAX	(SVG_LAYER_PIXELS_MAX / 2)

/* The least part of a pixel the shapes painted over a foreignObject's box leave open for the pixel to tell the box's share. */
#define SVG_COVER_OPEN		0.001f

/* The most layers let go that are kept, clean, for the next ones (a clip takes two at a time). */
#define SVG_SPARES		2

/* The most edges a sub-scanline reaches that are put in order one by one; more are sorted. */
#define SVG_CROSSINGS_SORTED	16U

/* The most opacity layers drawn at once; a deeper one fades its paints instead. */
#define SVG_FADE_DEPTH		4

/* The most patterns drawn at once, each inside the content of the one before. */
#define SVG_PATTERN_DEPTH	8
#define SVG_MARKER_DEPTH	8

/* The most pixels of a side of a pattern's tile. */
#define SVG_PATTERN_SIDE	4096

/* The most tiles of patterns kept, to be painted from again. */
#define SVG_TILES_KEPT		4

/* The device pixels of a period up to which a tile is drawn whole whatever the shape reaches of it, so that it can be kept. */
#define SVG_TILE_SMALL		256.0f

/* The most elements a chain of href templates takes. */
#define SVG_TEMPLATES_MAX	16

/* The most lengths of a stroke-dasharray kept. */
#define SVG_DASHES_MAX		VEC_DASHES_MAX

/* The elements outside a picture its digest folds one by one, and the urls of one computed style besides its filters'. */
#define SVG_NAMED_MAX		64
#define SVG_NAMES_URLS		7

/* A fill rule. */
enum svg_rule {
	SVG_NONZERO,
	SVG_EVENODD
};

/* The baseline of a font that text sits its y on (auto is the alphabetic one, or for alignment-baseline the dominant one). */
enum svg_baseline {
	SVG_BASELINE_AUTO,
	SVG_BASELINE_ALPHABETIC,
	SVG_BASELINE_MIDDLE,
	SVG_BASELINE_CENTRAL,
	SVG_BASELINE_HANGING,
	SVG_BASELINE_MATHEMATICAL,
	SVG_BASELINE_IDEOGRAPHIC,
	SVG_BASELINE_TOP,
	SVG_BASELINE_BOTTOM
};

/* A 2D affine transform: x' = a*x + c*y + e, y' = b*x + d*y + f. */
struct svg_matrix {
	float a;
	float b;
	float c;
	float d;
	float e;
	float f;
};

/* Where preserveAspectRatio puts a viewBox in its viewport: the share of the spare room on the left and the top, stretched, or covering. */
struct svg_aspect {
	float align_x;
	float align_y;
	int none;
	int slice;
};

/* The lengths that place a shape: css_style's svg_geometry in its order, then its width and height. */
enum svg_geometry {
	SVG_GEOMETRY_X,
	SVG_GEOMETRY_Y,
	SVG_GEOMETRY_CX,
	SVG_GEOMETRY_CY,
	SVG_GEOMETRY_R,
	SVG_GEOMETRY_RX,
	SVG_GEOMETRY_RY,
	SVG_GEOMETRY_WIDTH,
	SVG_GEOMETRY_HEIGHT,
	SVG_GEOMETRY_COUNT
};

/* The presentation state a shape inherits from its ancestors. */
struct svg_style {
	uint32_t fill;
	int fill_none;
	float fill_opacity;
	/* The alpha its paints are scaled by: its own opacity and its ancestors' not drawn on a layer. */
	float opacity;
	enum svg_rule rule;
	enum svg_rule clip_rule;
	uint32_t stroke;
	int stroke_none;
	float stroke_width;
	float stroke_opacity;
	int stroke_cap;
	/* The join at a corner (0 miter, 1 round, 2 bevel) and the miter limit. */
	int stroke_join;
	float stroke_miterlimit;
	/* The dashes and gaps in turn (none: solid), in user units, and how far into them the stroke starts. */
	float dashes[SVG_DASHES_MAX];
	unsigned dash_count;
	float dash_offset;
	/* The color currentColor stands for, and whether the fill and the stroke are it. */
	uint32_t color;
	int fill_current;
	int stroke_current;
	/* The font text is drawn with (its size in user units, its weight, whether it is monospace) and where text-anchor puts a line (0 start, 1 middle, 2 end). */
	float font_size;
	int font_weight;
	int monospace;
	int anchor;
	/* The css_language its own or an ancestor's lang declares, which a picture with no computed style picks its glyph forms by. */
	int language;
	/* The baseline its text's y is on: dominant-baseline (inherited) unless its own alignment-baseline names one. */
	enum svg_baseline baseline;
	enum svg_baseline align;
	/* visibility is hidden (or collapse): its own paints are not drawn, though its children's may be. */
	int invisible;
	/* pointer-events (css_pointer): which of its own paints a hit test finds. */
	int pointer;
	/* The id of the paint server (a gradient) the fill and the stroke name with a url(); empty for a plain paint. */
	char fill_ref[SVG_REF_MAX];
	char stroke_ref[SVG_REF_MAX];
	/* The ids of the marker elements for the start, middle and end vertices; empty for none. */
	char marker_start[SVG_REF_MAX];
	char marker_mid[SVG_REF_MAX];
	char marker_end[SVG_REF_MAX];
	/* Whether a reference that names no usable server paints what follows it (the fill or stroke, or currentColor) instead of nothing. */
	int fill_fallback;
	int stroke_fallback;
	/* The element's computed style, for its children's: one the engine keeps, or the style of a <use>'s copy of the element (valid until the element is drawn) (NULL: none). */
	const struct css_style *css;
	/* The lengths of the element's own computed style that place its shape, and the zoom they are under (0: it has no style, and its attributes are read). */
	struct css_length geometry[SVG_GEOMETRY_COUNT];
	float geometry_zoom;
};

/* One point of a shape's outline; a point with begin set starts a new subpath. */
struct svg_point {
	float x;
	float y;
	int begin;
	int closed;
	int smooth;
};

/* The outline being built: its points, in device space. */
struct svg_shape {
	struct svg_point *points;
	size_t count;
	size_t capacity;
};

/*
 * The size of the viewport (the viewBox, else the bitmap) that percentage
 * lengths of the picture being drawn are of.  Each thread has its own: it
 * belongs to the picture the thread draws.
 */
static PORTABLE_THREAD_LOCAL float svg_view_width;
static PORTABLE_THREAD_LOCAL float svg_view_height;

/* The most stops of a gradient that are kept. */
#define SVG_GRADIENT_STOPS	32

/* A gradient ready to paint: its stops and its geometry, in the gradient's own space (the space its inverse leads to). */
struct svg_gradient {
	int radial;
	/* How it continues outside [0, 1]: 0 pad, 1 reflect, 2 repeat. */
	int spread;
	unsigned count;
	float offsets[SVG_GRADIENT_STOPS];
	/* Straight red, green, blue and alpha in 0..1, the stop-opacity folded into the alpha. */
	float colors[SVG_GRADIENT_STOPS][4];
	float x1;
	float y1;
	float x2;
	float y2;
	float cx;
	float cy;
	float r;
	float fx;
	float fy;
};

/*
 * A pattern ready to paint: the pixels (premultiplied float RGBA, width by
 * height) of the rectangle (x, y, across, down) of the pattern's space, and
 * along which axes they repeat (else they hold all that is looked up there).
 */
struct svg_tile {
	float *pixels;
	int width;
	int height;
	float x;
	float y;
	float across;
	float down;
	int repeat_x;
	int repeat_y;
	/* The kept tile that holds the pixels (NULL: they are the holder's own). */
	struct svg_kept_tile *kept;
};

/* What the pixels of a tile of one period follow from. */
struct svg_tile_key {
	const struct dom_element *pattern;
	/* The period, the device pixels a step of its space takes, and the box's size where the content is in its units. */
	float x;
	float y;
	float width;
	float height;
	float scale_x;
	float scale_y;
	float box_width;
	float box_height;
	/* The viewport the content's percentages are of. */
	float view_width;
	float view_height;
	/* How deep in layers of opacity and in uses it was drawn: either may leave out some of the content. */
	int fades;
	int uses;
};

/* A tile of one period kept (no pixels: none), and how many paints look it up now (it is not replaced meanwhile). */
struct svg_kept_tile {
	struct svg_tile_key key;
	struct svg_tile tile;
	int painting;
};

/* A pattern as its tile is drawn: what is drawn and where its periods lie. */
struct svg_pattern {
	/* The pattern the paint names, whose style the content inherits, and the first of its chain with content. */
	const struct dom_element *named;
	const struct dom_element *content;
	/* One period of the tile in the pattern's space. */
	float x;
	float y;
	float width;
	float height;
	/* Its viewBox, when viewed; else whether its content is in the units of the box (bbox). */
	float view_box[4];
	int viewed;
	struct svg_aspect aspect;
	int boxed;
	float bbox[4];
	/* The periods the tile's pixels lie over: their origins, at most two along each axis. */
	float origin_x[2];
	float origin_y[2];
	int columns;
	int rows;
};

/* What a paint server reference leads to. */
enum svg_server {
	SVG_SERVER_INVALID,
	SVG_SERVER_NONE,
	SVG_SERVER_SOLID,
	SVG_SERVER_GRADIENT,
	SVG_SERVER_PATTERN
};

/*
 * A bitmap (or a gradient) a shape is filled from instead of a color: the bitmap covers the
 * rectangle (x, y, width, height) of the user space, and a device pixel finds
 * its texel through the inverse of the transform it was drawn with.
 */
struct svg_source {
	const struct img_bitmap *bitmap;
	/* A gradient the pixel's user-space point is looked up in, instead of a bitmap (NULL: the bitmap). */
	const struct svg_gradient *gradient;
	/* A pattern's tile the pixel's point of the pattern's space is looked up in, instead (NULL: none). */
	const struct svg_tile *tile;
	struct svg_matrix inverse;
	float x;
	float y;
	float width;
	float height;
};

/* The most pictures of data: URLs a picture of its own document keeps while it is drawn (more are not drawn). */
#define SVG_EMBEDDED_MAX 64

/* The pictures the <image>s of a picture of its own document hold in data: URLs, decoded as the drawing meets them. */
struct svg_embedded {
	const struct dom_element *elements[SVG_EMBEDDED_MAX];
	struct img_bitmap bitmaps[SVG_EMBEDDED_MAX];
	int count;
};

/* What one picture's drawing has done so far: the <use> and clip paths being drawn, and its totals. */
struct svg_run {
	const struct dom_element *uses[SVG_USE_DEPTH];
	/* The element each of them draws, the top of its copy. */
	const struct dom_element *targets[SVG_USE_DEPTH];
	int use_count;
	/* How many of them are outside the mask being drawn: its content is styled where it stands, not as part of their copies. */
	int use_styled;
	/* The clip paths and masks being drawn (each is not applied inside itself), and how many of them are masks. */
	const struct dom_element *clips[SVG_CLIP_DEPTH];
	int clip_count;
	int mask_count;
	/* The patterns being drawn: none is drawn inside itself. */
	const struct dom_element *patterns[SVG_PATTERN_DEPTH];
	int pattern_count;
	/* The markers being drawn: none is drawn inside itself. */
	const struct dom_element *markers[SVG_MARKER_DEPTH];
	int marker_count;
	/* The tiles kept, and the one replaced next. */
	struct svg_kept_tile tiles[SVG_TILES_KEPT];
	int tiles_next;
	unsigned long visits;
	/* The elements visited for bounding boxes, and whether the last box or basic shape could not be told (no font, visit limit, or auto-sized image). */
	unsigned long box_visits;
	int box_unknown;
	/* When set, svg_reference_box for run->root returns root_box (the CSS-px box of the root clip-path). */
	int root_clip_box;
	float root_box[4];
	unsigned long layer_pixels;
	/* The opacity layers being drawn. */
	int fades;
	/* Whether strokes are drawn in their dashes (svg_image_dashed); else they are solid. */
	int dashed;
	/* The pixels (all transparent) and the coverage rows of layers let go: the layers of a picture are all of its size. */
	float *spare_pixels[SVG_SPARES];
	float *spare_coverage[SVG_SPARES];
	int spare_count;
	/* What styles the SVG elements: the page's engine, the root's own style and the root (all NULL when the picture has none). */
	struct css_engine *css;
	const struct css_style *root_style;
	const struct dom_element *root;
	/* Two scratch styles for the computed styles of the SVG elements (NULL: their CSS is not looked at). */
	struct css_style *scratch;
	/*
	 * Set when a style was computed here that the engine's svg_epoch and the markup do not stand for: one it keeps none
	 * of, or a use's copy of an element whose style the engine does not keep current.
	 */
	int computed;
	/* The fonts text is drawn with (NULL: text draws nothing), and the document's scope of web fonts. */
	struct text_system *text;
	uint32_t font_scope;
	/* Set by the style digest when it met a <text>, whose picture follows the fonts. */
	int has_text;
	/*
	 * What the style digest gathers of the ids the picture names (naming set): PAGE_SVG_NAMES_* (names), the subtree
	 * whose markup the digest has already (counted), and the elements outside it folded so far (so that elements
	 * naming each other end).
	 */
	int naming;
	int names;
	const struct dom_node *counted;
	const struct dom_element *named[SVG_NAMED_MAX];
	int named_count;
	/*
	 * The foreignObject whose cover is drawn (page_svg_cover; NULL: the picture), or that a hit test looks for too (then
	 * the rest of these stay as they are): whether the shapes painted after it are
	 * being drawn alone in their colors (else it is white and they are black), whether the drawing has reached it, and
	 * whether its white is being filled.
	 */
	const struct dom_element *cover;
	int front;
	int reached;
	int covering;
	/* The page whose SVG documents a use may name by URL (NULL: a use names an element of its own document only). */
	struct page *page;
	/* The pictures the document holds itself, when it is drawn as an image and has no page to fetch with (NULL otherwise). */
	struct svg_embedded *embedded;
	/*
	 * A hit test instead of a drawing (hit_mode): the point, in the bitmap's
	 * pixels; whether the shape being filled covers it; and the element drawn
	 * topmost there so far (a shape, or the outermost <use> it is drawn for).
	 */
	int hit_mode;
	float hit_x;
	float hit_y;
	int hit_covered;
	const struct dom_element *hit;
	/*
	 * A search for where an element is instead of a drawing (find not NULL, with hit_mode): the element, where to put its
	 * place (svg_find_place), and whether it has one.
	 */
	const struct dom_element *find;
	struct page_svg_place *place;
	int placed;
	/* Set when the search also gives the element's matrices, whether or not it is drawn (page_svg_geometry). */
	int matrices;
	/* Where the search records the characters of the text it looks for (page_svg_geometry), or NULL. */
	struct bind_svg_chars *chars;
	/* Where a hit test keeps the place among the picture's texts nearest its point (page_svg_text_near), or NULL. */
	struct svg_text_near *near;
};

/* Where a UTF-16 unit of a text comes from: a text node and the place in its data. */
struct svg_text_source {
	const struct dom_node *node;
	size_t offset;
};

/* The place among a picture's texts nearest a point: the boundary beside the nearest character, and the square of how far its cell is. */
struct svg_text_near {
	struct svg_text_source place;
	float distance;
	int found;
};

struct svg_canvas;
struct svg_record;

/*
 * Where the drawing of a picture goes: the canvas's pixels (the CPU's
 * sink), or the shapes of a picture recorded for the GPU (the recording
 * sink).  fill fills a shape; apart makes a layer of the size of the
 * model (svg_cpu_apart's work); join puts a layer onto the canvas,
 * scaled by the mask's alpha (NULL: 1) and the opacity
 * (svg_cpu_join's work); drop lets a layer go (after a join, or
 * in place of one when the drawing failed).
 */
struct svg_sink {
	int (*fill)(struct svg_canvas *canvas, const struct svg_shape *shape, uint32_t color, float alpha, enum svg_rule rule,
	    const struct svg_source *source);
	int (*apart)(struct svg_canvas *layer, const struct svg_canvas *model);
	int (*join)(struct svg_canvas *canvas, const struct svg_canvas *layer, const struct svg_canvas *mask, float opacity, int blend);
	void (*drop)(struct svg_canvas *layer);
};

/* The bitmap being drawn: premultiplied float RGBA, and a row's coverage. */
struct svg_canvas {
	float *pixels;
	float *coverage;
	int width;
	int height;
	/* The rows and columns drawn on so far, [top, bottom) by [left, right); none when top >= bottom. */
	int top;
	int bottom;
	int left;
	int right;
	struct svg_run *run;
	/* Where the drawing goes (svg_sink_cpu, or svg_sink_record). */
	const struct svg_sink *sink;
	/* The recording sink's: the picture being recorded, and the layer this canvas is (0: the picture itself). */
	struct svg_record *record;
	int frame;
};

/*
 * The filter of an element as it is drawn: the element, its computed filter
 * list (the engine's shared value) and the zoom the list's lengths are under.
 */
struct svg_filter_use {
	const struct dom_element *element;
	const struct css_filter *filters;
	int count;
	float zoom;
};

/* What a filter's flood colors are styled from: the run and the <filter>'s own style. */
struct svg_filter_flood_context {
	struct svg_run *run;
	const struct css_style *parent;
};

/* An svg's size and its transform from the viewBox to the bitmap (svg_size). */
struct svg_frame {
	int pixel_width;
	int pixel_height;
	struct svg_matrix matrix;
	/* What the bitmap tells of its size (img_bitmap's no_ratio, has_natural, natural_width, natural_height, view_ratio, box_ratio). */
	int no_size;
	/* The sides with no size of their own (IMG_NO_WIDTH, IMG_NO_HEIGHT). */
	int missing_sides;
	int natural_set;
	int natural_width;
	int natural_height;
	float view_ratio;
	float box_ratio;
	/* The viewport percentage lengths are of (svg_view_width, svg_view_height while it is drawn). */
	float view_width;
	float view_height;
	/* The shown size before shrink (in device pixels when out_width > 0, else CSS pixels). */
	float shown_width;
	float shown_height;
};

/* What the CPU's sink's row composite needs for each row a shape touches (svg_cpu_row). */
struct svg_row_context {
	struct svg_canvas *canvas;
	uint32_t color;
	float alpha;
	const struct svg_source *source;
};

/* The most layers a recording keeps open at once (a layer's frame stays open while what it holds is drawn). */
#define SVG_RECORD_LAYERS	(SVG_CLIP_DEPTH + SVG_FADE_DEPTH + 8)

/*
 * A shape of the picture being recorded: where its points and subpath
 * starts are in the record's arrays, its rule, its straight color and its
 * alpha (not yet rounded to a byte), the layer it was drawn on, and the
 * pixels it may cover ([left, right) by [top, bottom)).
 */
struct svg_rshape {
	size_t first_point;
	size_t first_start;
	uint32_t point_count;
	uint32_t start_count;
	int evenodd;
	uint32_t color;
	float alpha;
	int frame;
	int left;
	int top;
	int right;
	int bottom;
};

/* A layer being recorded: the number of shapes when it was made, and whether it is still being drawn. */
struct svg_rframe {
	size_t first;
	int open;
};

/*
 * A picture being recorded (svg_sink_record): the shapes drawn so far, with
 * their points (x, y pairs) and subpath starts (each from its shape's first
 * point), and the layers (frame 0 is the picture itself).  ineligible is set
 * by what cannot be recorded, error by memory that could not be had.
 */
struct svg_record {
	int width;
	int height;
	struct svg_rshape *shapes;
	size_t shape_count;
	size_t shape_capacity;
	float *points;
	size_t point_count;
	size_t point_capacity;
	uint32_t *starts;
	size_t start_count;
	size_t start_capacity;
	struct svg_rframe *frames;
	size_t frame_count;
	size_t frame_capacity;
	size_t open_count;
	int ineligible;
	int error;
};

/* What a coverage scan keeps of a shape's extent (svg_coverage_row). */
struct svg_coverage_context {
	float *cover;
	int left;
	int top;
	int width;
	int height;
};

/* One edge for the scanline: its upper end first, and its direction. */
struct svg_edge {
	float x0;
	float y0;
	float x1;
	float y1;
	int direction;
};

/* An edge the sub-scanline crosses, and where. */
struct svg_crossing {
	float x;
	const struct svg_edge *edge;
};

/*
 * Presentation attributes and inline style declarations handled directly by
 * svg_style_read without creating a CSS engine.  font-size is listed first so
 * em lengths in subsequent attributes (such as stroke-width) use it.
 * svg_image_needs_css shares this table so the fast path and CSS trigger
 * cannot drift apart.
 */
static const char *const svg_fast_style_names[] = {
	"font-size", "fill", "fill-opacity", "opacity", "fill-rule", "clip-rule",
	"stroke", "stroke-width", "stroke-opacity", "stroke-linecap",
	"stroke-linejoin", "stroke-miterlimit", "stroke-dasharray",
	"stroke-dashoffset", "color", "font-weight", "font-family",
	"text-anchor", "dominant-baseline", "alignment-baseline", "visibility",
	"marker-start", "marker-mid", "marker-end"
};

/*
 * The declarations of a style attribute that change what is drawn only
 * through the CSS engine.  Any other name svg_style_read does not read
 * (enable-background, font-variant, -inkscape-stroke and the like, which
 * drawing programs write on every element) draws nothing either way, so it
 * is not worth an engine.
 */
static const char *const svg_css_style_names[] = {
	"transform", "-webkit-transform", "transform-origin", "-webkit-transform-origin", "transform-box",
	"translate", "rotate", "scale", "font", "all",
	"mask-image", "-webkit-mask-image", "-webkit-mask", "filter", "-webkit-filter"
};

/* The same for the lengths of a shape, which the svg element itself does not take here. */
static const char *const svg_css_geometry_names[] = { "x", "y", "width", "height", "cx", "cy", "r", "rx", "ry", "d" };

/* The properties of an svg's own style attribute that place or fade its box, and change nothing its picture is drawn of. */
static const char *const svg_box_properties[] = {
	"opacity", "transform", "-webkit-transform", "transform-origin", "translate", "rotate", "scale",
	"left", "top", "right", "bottom", "z-index", "will-change", "transition", "cursor", "pointer-events"
};

static const char *svg_attribute(const struct dom_element *element, const char *name, struct wb_buffer *buffer);
static const char *svg_style_text(const struct dom_element *element, struct wb_buffer *buffer);
static int svg_name_is(const struct dom_element *element, const char *name);
static int svg_same_name(const struct vm_string *string, const char *name);
static int svg_number(const char **cursor, float *value);
static int svg_lone_number(const char **cursor, float *value);
static int svg_side(float side);
static float svg_shown_shrink(float width, float height);
static void svg_skip(const char **cursor);
static float svg_length(const char *text, float font_size, int *valid);
static int svg_unit_size(const char **cursor, float font_size, float *size);
static float svg_root_font_size(const struct dom_element *svg, const struct page_svg_paint *paint);
static int svg_is_space(char letter);
static int svg_at_end(const char *cursor);
static size_t svg_without_important(const char *text, size_t length);
static int svg_parse_color(const char *text, uint32_t *color, int *none, int *current);
static void svg_style_apply(struct svg_style *style, struct dom_document *document, const char *name, const char *value);
static void svg_style_read(const struct dom_element *element, struct svg_style *style, int *hidden, int root);
static void svg_style_language(const struct dom_element *element, struct svg_style *style);
static int svg_root_skips(const char *name);
static void svg_style_clip(const struct svg_run *run, struct svg_style *style);
static void svg_family_parse(const char *value, int *monospace);
static int svg_word_is(const uint16_t *units, size_t length, const char *word);
static void svg_baseline_parse(const char *value, int alignment, enum svg_baseline *baseline);
static int svg_matrix_parse(const char *text, struct svg_matrix *matrix);
static int svg_transform_of(const struct dom_element *element, const struct css_style *computed, float font_size, struct svg_matrix *local);
static void svg_bounds_union(float bounds[4], int *has, const float rect[4]);
static void svg_bounds_transform(float bounds[4], int *has, const float rect[4], const struct svg_matrix *matrix);
static int svg_reference_box(struct svg_run *run, const struct dom_element *element, const struct svg_style *style, int with_stroke, float box[4], int *found);
static int svg_reference_box_walk(struct svg_run *run, const struct dom_element *element, const struct dom_element *use, const struct svg_style *style, int with_stroke, float box[4], int *has, int depth);
static int svg_shape_stroke_bbox(const struct svg_shape *shape, const struct svg_style *style, float box[4]);
static void svg_matrix_multiply(struct svg_matrix *result, const struct svg_matrix *left, const struct svg_matrix *right);
static int svg_clip_geometry_element(const struct dom_element *element);
static int svg_clip_matrix(void *context, const struct dom_element *element, const struct vm_string *url, float width, float height, float zoom,
    const struct dom_element **clip_out, struct css_engine **css_out, struct svg_matrix *base);
static int svg_clip_clipped(const struct dom_element *element, const struct css_style *kept);
static int svg_clip_lines(const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style, struct vec_lines *lines);
static int svg_walk(struct svg_canvas *canvas, const struct dom_node *node, const struct svg_matrix *parent, const struct svg_style *inherited, int depth);
static int svg_find_place(struct svg_canvas *canvas, const struct dom_element *svg, const struct svg_matrix *matrix, const struct svg_style *style);
static void svg_matrix_give(const struct svg_matrix *matrix, float values[6]);
static void svg_empty_box(const struct dom_element *element, const struct svg_style *style, float box[4]);
static const struct dom_node *svg_switch_choice(const struct dom_node *node);
static int svg_draw_element(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style);
static const struct img_bitmap *svg_embedded_picture(struct svg_embedded *embedded, const struct dom_element *element);
static void svg_embedded_free(struct svg_embedded *embedded);
static int svg_image_rect(const struct svg_run *run, const struct dom_element *element, const struct svg_style *style, float box[4], const struct img_bitmap **bitmap_out, float natural_out[4]);
static int svg_draw_image(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style);
static int svg_image_reduce(const struct img_bitmap *bitmap, float wide, float tall, struct img_bitmap *reduced);
static int svg_outline_of(const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style, struct svg_shape *shape);
static int svg_draw_use(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style, int depth);
static int svg_draw_target(struct svg_canvas *canvas, const struct dom_element *element, const struct dom_element *use, const struct svg_matrix *matrix, const struct svg_style *style, int depth);
static int svg_needs_layer(const struct dom_element *element, const struct svg_style *style);
static int svg_draw_faded(struct svg_canvas *canvas, const struct dom_element *element, const struct dom_element *use, const struct dom_element *clip, const struct css_shape *clip_shape, const struct dom_element *mask, const struct svg_matrix *matrix, struct svg_style *style, const struct svg_filter_use *filter, float inherited, int depth);
static const struct svg_filter_use *svg_filter_of(const struct svg_run *run, const struct dom_element *element, const struct css_style *computed, struct svg_filter_use *filter);
static int svg_draw_filtered(struct svg_canvas *canvas, const struct dom_element *element, const struct dom_element *use, int is_viewport, float inner_width, float inner_height, const struct svg_matrix *matrix, const struct svg_style *style, const struct svg_filter_use *filter, float opacity, int depth);
static int svg_filter_layer(struct svg_canvas *layer, const struct svg_style *style, const struct svg_filter_use *filter, const struct svg_matrix *matrix);
static int svg_filter_resize(const float *from, int stride, const int from_box[4], struct svg_filter_image *image, int box[4], const int new_box[4]);
static int svg_filter_move(const struct svg_canvas *layer, struct svg_filter_image *image, int box[4], const int new_box[4]);
static int svg_filter_css_function(const struct svg_canvas *layer, const struct svg_filter_use *filter, const struct svg_matrix *matrix, const struct css_filter *function, struct svg_filter_image *image, int box[4]);
static int svg_filter_reference(const struct svg_canvas *layer, const struct svg_style *style, const struct svg_filter_use *filter, const struct svg_matrix *matrix, const struct css_filter *function, struct svg_filter_image *image, int box[4]);
static void svg_filter_region_pixels(const struct svg_canvas *layer, const struct svg_matrix *matrix, const float region[4], int box[4]);
static void svg_filter_flood_of(void *context, const struct dom_element *primitive, uint32_t *color, float *opacity);
static void svg_filter_shift(const struct svg_matrix *matrix, float zoom, float dx, float dy, float *shift_x, float *shift_y);
static int svg_draw_node(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style, int depth);
static int svg_draw_cover(struct svg_canvas *canvas, const struct svg_style *style);
static float svg_cover_share(const struct svg_canvas *whole, const struct svg_canvas *shapes, size_t index);
static uint32_t svg_cover_texel(const float *pixel);
static int svg_draw_effect_target(struct svg_canvas *canvas, const struct dom_element *element, int is_viewport, float inner_width, float inner_height, const struct svg_matrix *matrix, const struct svg_style *style, int depth);
static int svg_draw_clipped(struct svg_canvas *canvas, const struct dom_element *element, int is_viewport, float inner_width, float inner_height, const struct svg_matrix *matrix, const struct svg_style *style, const struct dom_element *clip, const struct dom_element *inner, const struct css_shape *inner_shape, const struct svg_filter_use *filter, float opacity, int depth);
static int svg_draw_shape_clipped(struct svg_canvas *canvas, const struct dom_element *element, int is_viewport, float inner_width, float inner_height, const struct svg_matrix *matrix, const struct svg_style *style, const struct css_shape *clip_shape, const struct svg_filter_use *filter, float opacity, int depth);
static float svg_shape_css_length(const struct css_length *length, float reference, float zoom);
static int svg_clip_shape_build(struct svg_run *run, const struct dom_element *element, const struct svg_style *style, const struct css_shape *spec, const struct svg_matrix *matrix, struct svg_shape *out, enum svg_rule *rule);
static int svg_hit_in_clip(struct svg_canvas *canvas, const struct dom_element *clip, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style, int depth, int *inside);
static int svg_clip_content(struct svg_canvas *canvas, const struct dom_element *clip, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style, int depth);
static const struct dom_element *svg_effect_of(const struct svg_run *run, const struct dom_element *element, const struct css_style *computed, const char *name, const char *kind);
static const struct dom_element *svg_effect_named(const struct svg_run *run, const struct dom_element *element, const char *text, int css, const char *kind);
static const char *svg_style_declaration(const struct dom_element *element, const char *name, struct wb_buffer *buffer);
static void svg_content_start(struct svg_run *run, const struct dom_element *holder, struct svg_style *style);
static int svg_mask_boxed(const struct dom_element *mask, const char *name, int fallback);
static float svg_mask_fraction(const struct dom_element *mask, const char *name, float fallback);
static int svg_mask_region(struct svg_run *run, const struct dom_element *mask, const struct dom_element *element, const struct svg_style *style, float region[4], int *regional);
static void svg_mask_region_in(const struct dom_element *mask, const char *units, const float box[4], float font_size, float region[4]);
static void svg_mask_cover(struct svg_run *run, const struct dom_element *element, const struct svg_matrix *matrix, const float *region, int mode, struct svg_canvas *mask);
static int svg_shape_point(struct svg_shape *shape, const struct svg_matrix *matrix, float x, float y, int flags);
static int svg_shape_path(struct svg_shape *shape, const struct svg_matrix *matrix, const char *text);
static int svg_shape_arc(struct svg_shape *shape, const struct svg_matrix *matrix, float x0, float y0, float rx, float ry, float rotation, int large, int sweep, float x1, float y1);
static int svg_shape_ellipse(struct svg_shape *shape, const struct svg_matrix *matrix, float cx, float cy, float rx, float ry);
static int svg_shape_rect(struct svg_shape *shape, const struct svg_matrix *matrix, float x, float y, float width, float height, float rx, float ry);
static int svg_shape_points(struct svg_shape *shape, const struct svg_matrix *matrix, const char *text);
static int svg_fill(struct svg_canvas *canvas, const struct svg_shape *shape, uint32_t color, float alpha, enum svg_rule rule);
static int svg_fill_source(struct svg_canvas *canvas, const struct svg_shape *shape, uint32_t color, float alpha, enum svg_rule rule, const struct svg_source *source);
static int svg_matrix_invert(const struct svg_matrix *matrix, struct svg_matrix *inverse);
static int svg_css_style(const struct svg_run *run, struct dom_element *node, struct css_style *scratch, const struct css_style **out);
static const struct css_style *svg_css_of(struct svg_run *run, const struct dom_element *element, const struct css_style *parent, struct css_style **copy, const struct css_style **kept);
static void svg_css_apply(struct svg_style *style, struct dom_document *document, const struct css_style *computed, int *hidden);
static void svg_ref_copy(char *out, struct dom_document *document, const char *text);
static int svg_ref_decode(char *out, size_t capacity, const char *text, size_t length, int css);
static size_t svg_ref_end(const char *text);
static int svg_hex_digit(char byte);
static const struct dom_element *svg_find_fragment(const struct dom_node *node, const char *fragment);
static uint64_t svg_hash_paint(uint64_t hash, const struct css_style *computed);
static uint64_t svg_hash_bytes(uint64_t hash, const void *data, size_t length);
static uint64_t svg_hash_shape(uint64_t hash, const struct css_shape *shape);
static int svg_is_paint_def(const struct dom_element *element);
static int svg_has_paint_defs(const struct dom_node *first, int depth);
static int svg_digest_defs_walk(struct svg_run *run, struct dom_node *first, const struct css_style *parent, struct css_style *scratch, uint64_t *hash, int depth);
static int svg_digest_walk(struct svg_run *run, struct dom_node *first, const struct css_style *parent, struct css_style *scratch, uint64_t *hash, int depth);
static int svg_digest_use(struct svg_run *run, const struct dom_element *use, const struct css_style *style, struct css_style *scratch, uint64_t *hash, int depth);
static void svg_digest_names(struct svg_run *run, const struct dom_element *element, const struct css_style *block, struct css_style *scratch, uint64_t *hash, int depth);
static void svg_digest_named(struct svg_run *run, const struct dom_element *element, const char *id, struct css_style *scratch, uint64_t *hash, int depth);
static void svg_digest_unfollowed(struct svg_run *run, const struct dom_element *element, uint64_t *hash);
static int svg_digest_counted(const struct svg_run *run, const struct dom_element *element);
static void svg_clip_viewport(const struct dom_element *clip, float *view_width, float *view_height);
static uint64_t svg_hash_string(uint64_t hash, const struct vm_string *string);
static uint64_t svg_hash_markup(uint64_t hash, const struct dom_node *node, int depth);
static uint64_t svg_hash_root_style(uint64_t hash, const struct vm_string *value);
static int svg_value_references(const struct vm_string *value, int reference);
static int svg_references_below(const struct dom_node *node, int depth);
static int svg_references_of(const struct dom_element *element);
static void svg_dashes_parse(struct svg_style *style, const char *value);
static int svg_dash_length(const struct svg_style *style, const char **cursor, float *length);
static int svg_stroke_dashed(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_shape *shape, const struct svg_matrix *matrix, const struct svg_style *style, uint32_t color, float alpha, const struct svg_source *source, int *drawn);
static int svg_stroke(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_shape *shape, const struct svg_matrix *matrix, const struct svg_style *style, uint32_t color, float alpha, const struct svg_source *source);
static void svg_composite_row(struct svg_canvas *canvas, int row, int left, int right, uint32_t color, float alpha, const struct svg_source *source);
static struct dom_element *svg_find_root(struct dom_node *node, int depth);
static int svg_image_dashed(const struct dom_node *root);
static int svg_comment_names_sheet(const struct dom_character_data *comment);
static int svg_image_render(struct page *page, struct dom_element *svg, struct img_bitmap *bitmap, int width, int height, int dashed, int measure, int exact);
static int svg_image_decode(struct page *page, const unsigned char *bytes, size_t length, struct img_bitmap *bitmap, int width, int height, int exact);
static int svg_image_sheets(struct page *page, struct dom_node *node, struct css_engine **engine, int depth);
static int svg_fast_style_handles(const struct vm_string *text, size_t name_start, size_t name_length, size_t value_start, size_t value_length, int root);
static int svg_style_attr_needs_css(const struct vm_string *style, int root);
static int svg_image_needs_css(const struct dom_node *node, int depth);
static enum svg_server svg_gradient_resolve(struct svg_run *run, const struct dom_element *root, const struct dom_element *named, uint32_t current_color, const float bbox[4], const struct svg_matrix *matrix, struct svg_gradient *gradient, struct svg_matrix *inverse, uint32_t *solid);
static unsigned svg_template_chain(const struct dom_element *root, const struct dom_element *named, int (*is_kind)(const struct dom_element *element), const struct dom_element **chain);
static int svg_is_gradient(const struct dom_element *element);
static int svg_is_pattern(const struct dom_element *element);
static int svg_chain_says(const struct dom_element *const *chain, unsigned count, const char *name, const char *value);
static float svg_server_font_size(struct svg_run *run, const struct dom_element *element);
static const char *svg_chain_attribute(const struct dom_element *const *chain, unsigned count, int kind, const char *name, struct wb_buffer *buffer, const struct dom_element **owner);
static float svg_gradient_coordinate(struct svg_run *run, const struct dom_element *const *chain, unsigned count, int kind, const char *name, const char *axis, int user_space, const char *fallback);
static void svg_chain_transform(struct svg_run *run, const struct dom_element *const *chain, unsigned count, const char *name, struct svg_matrix *transform);
static int svg_paint_server(struct svg_canvas *canvas, const struct dom_element *root, const char *ref, uint32_t current_color, const float bbox[4], const struct svg_matrix *matrix, const struct svg_shape *shape, float margin, struct svg_gradient *gradient, struct svg_tile *tile, struct svg_source *source, uint32_t *solid, enum svg_server *server);
static int svg_pattern_resolve(struct svg_canvas *canvas, const struct dom_element *root, const struct dom_element *named, const float bbox[4], const struct svg_matrix *matrix, const struct svg_shape *shape, float margin, struct svg_tile *tile, struct svg_matrix *inverse, enum svg_server *server);
static int svg_definition_hidden(const struct svg_run *run, const struct dom_element *named);
static const struct dom_element *svg_pattern_content(const struct dom_element *const *chain, unsigned count);
static int svg_shape_device_bounds(const struct svg_shape *shape, int width, int height, float margin, float bounds[4]);
static void svg_pattern_axis(float low, float high, float origin, float period, float scale, float *start, float *length, int *pixels, int *repeat);
static int svg_pattern_periods(float origin, float period, float start, float length, int repeat, float origins[2]);
static int svg_pattern_draw(struct svg_canvas *canvas, const struct svg_pattern *pattern, struct svg_tile *tile);
static void svg_tile_key_of(struct svg_tile_key *key, const struct svg_pattern *pattern, float scale_x, float scale_y);
static struct svg_kept_tile *svg_tile_find(struct svg_run *run, const struct svg_tile_key *key);
static void svg_tile_keep(struct svg_run *run, const struct svg_tile_key *key, struct svg_tile *tile);
static void svg_tile_release(struct svg_tile *tile);
static void svg_tiles_free(struct svg_run *run);
static int svg_tile_canvas(struct svg_canvas *canvas, struct svg_run *run, int width, int height);
static void svg_pattern_copy(struct svg_canvas *whole, const struct svg_canvas *part, const struct svg_pattern *pattern, const struct svg_tile *tile, int column, int row);
static void svg_tile_at(const struct svg_tile *tile, float x, float y, float out[4]);
static void svg_tile_texels(float at, int size, int repeat, int *first, int *second, float *share);
static void svg_gradient_at(const struct svg_gradient *gradient, float x, float y, float out[4]);
static void svg_shape_user_bbox(const struct svg_shape *shape, const struct svg_matrix *matrix, float bbox[4]);
static int svg_paint_fallback(const char *value, uint32_t *color, int *current);
static const char *svg_href(const struct dom_element *element, struct wb_buffer *buffer);
static const struct dom_element *svg_use_target(const struct svg_run *run, const struct dom_element *use, int depth);
static float svg_parse_attribute_number(const struct dom_element *element, const char *name, float font_size, float fallback);
static float svg_percent_length(const char *text, const char *name, float fallback);
static float svg_geometry_of(const struct dom_element *element, const struct svg_style *style, enum svg_geometry which, float fallback);
static int svg_view_box_read(const struct dom_element *element, float box[4]);
static void svg_aspect_read(const struct dom_element *element, struct svg_aspect *aspect);
static void svg_view_box_matrix(const float box[4], float width, float height, const struct svg_aspect *aspect, struct svg_matrix *matrix);
static int svg_overflow_clips(const struct dom_element *element);
static int svg_viewport_transform(const struct dom_element *element, const struct dom_element *use, float font_size, float rect[4], struct svg_matrix *inner, float *view_width, float *view_height);
static int svg_draw_viewport(struct svg_canvas *canvas, const struct dom_element *element, const struct dom_element *use, const struct svg_matrix *matrix, const struct svg_style *style, int depth);
static int svg_cpu_join(struct svg_canvas *canvas, const struct svg_canvas *layer, const struct svg_canvas *mask, float opacity, int blend);
static void svg_blend_pixel(float *pixel, const float *source, float cover, int blend);
static int svg_cpu_apart(struct svg_canvas *canvas, const struct svg_canvas *model);
static int svg_cpu_ready(struct svg_canvas *canvas);
static void svg_cpu_drop(struct svg_canvas *layer);
static int svg_cpu_fill(struct svg_canvas *canvas, const struct svg_shape *shape, uint32_t color, float alpha, enum svg_rule rule, const struct svg_source *source);
static void svg_cpu_row(void *context, int row, int left, int right, const float *coverage);
static int svg_record_fill(struct svg_canvas *canvas, const struct svg_shape *shape, uint32_t color, float alpha, enum svg_rule rule, const struct svg_source *source);
static int svg_record_apart(struct svg_canvas *layer, const struct svg_canvas *model);
static int svg_record_join(struct svg_canvas *canvas, const struct svg_canvas *layer, const struct svg_canvas *mask, float opacity, int blend);
static void svg_record_drop(struct svg_canvas *layer);
static void svg_style_start(const struct dom_element *svg, const struct page_svg_paint *paint, int stretch, struct svg_run *run, struct svg_style *style);
static void svg_coverage_row(void *context, int row, int left, int right, const float *coverage);
static int svg_scan(int width, int height, float *coverage, const struct svg_shape *shape, enum svg_rule rule, void (*emit)(void *context, int row, int left, int right, const float *coverage), void *context);
static int svg_edge_order(const void *a, const void *b);
static int svg_crossing_order(const void *a, const void *b);
static int svg_size(const struct dom_element *svg, int out_width, int out_height, int stretch, int bounded, const struct page_svg_paint *paint, struct svg_frame *frame);
static int svg_visit(struct svg_run *run);
static int svg_layers_allowed(const struct svg_canvas *canvas, int count);
static int svg_group_only_uses(const struct dom_element *element);
static int svg_use_circular(const struct svg_run *run, const struct dom_element *use, const struct dom_element *target);
static int svg_render(const struct dom_element *svg, struct img_bitmap *bitmap, int out_width, int out_height, int stretch, int dashed, int exact, float device_scale, const struct page_svg_paint *paint, struct text_system *text, struct svg_run *hit);
static int svg_never_drawn(const struct dom_element *element);
struct svg_text;
struct svg_text_lists;
static int svg_text_list_read(const struct dom_element *element, const char *name, int rotate, float font_size, struct wb_vector *values);
static int svg_text_lists_enter(struct svg_text *text, const struct dom_element *element, float font_size, struct svg_text_lists *lists);
static void svg_text_lists_leave(struct svg_text *text, struct svg_text_lists *lists);
static int svg_text_list_find(const struct svg_text *text, int which, float *value);
static int svg_text_step(struct svg_text *text, const struct svg_style *style);
static int svg_text_chunk_begin(struct svg_text *text, int anchor, float x);
static int svg_text_record(struct svg_text *text, size_t units, float advance, float ascent, float descent);
static void svg_text_near_glyph(const struct svg_text *text, const struct text_shaped *shaped, float advance, float ascent, float descent);
static void svg_text_turn(const struct svg_text *text, struct svg_matrix *around);
static int svg_text_glyph_place(struct svg_text *text, const struct dom_element *element, const struct svg_style *style, struct svg_shape *shape, const struct text_font *font, const struct text_metrics *vertical, float size, uint32_t code_point, const struct text_glyph *glyph, float advance, const struct svg_matrix *around);
static int svg_draws_nothing(const struct dom_element *svg);
static int svg_text_color_glyph(struct svg_text *text, const struct dom_element *element, const struct svg_style *style, struct svg_shape *shape, const struct text_font *font, float size, uint32_t code_point);
static int svg_draw_text(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style);
static int svg_text_box(struct svg_run *run, const struct dom_element *element, const struct svg_style *style, float box[4], int *has);
static void svg_pointer_paints(struct svg_style *style);
static int svg_paint_shape(struct svg_canvas *canvas, const struct dom_element *element, struct svg_shape *shape, const struct svg_matrix *matrix, const struct svg_style *style);
static int svg_has_markers(const struct dom_element *element, const struct svg_style *style);
static int svg_paint_markers(struct svg_canvas *canvas, const struct dom_element *element, const struct svg_matrix *matrix, const struct svg_style *style);
static int svg_shape_covers(const struct svg_shape *shape, float x, float y, enum svg_rule rule);

/* The sink that draws on the canvas's own pixels. */
static const struct svg_sink svg_sink_cpu = {
	svg_cpu_fill,
	svg_cpu_apart,
	svg_cpu_join,
	svg_cpu_drop
};

/* The sink that records the shapes of a picture. */
static const struct svg_sink svg_sink_record = {
	svg_record_fill,
	svg_record_apart,
	svg_record_join,
	svg_record_drop
};

/*
 * Draws an <svg> element into a new bitmap at its width and height (its
 * viewBox's size when it has none), or (width and height not 0) in a
 * viewport of that size, the size it is laid out at: the viewBox meets it,
 * and without one a user unit is a pixel, nothing stretched.
 *
 * Returns 0, or an errno value (EINVAL for an svg with no area).
 */
int
page_svg_render(
	const struct dom_element *svg,
	struct img_bitmap *bitmap,
	int out_width,
	int out_height,
	const struct page_svg_paint *paint)
{
	float device_scale;

	device_scale = paint != NULL && paint->page != NULL && paint->page->device_scale > 0.0 ? (float)paint->page->device_scale : 1.0f;
	return svg_render(svg, bitmap, out_width, out_height, 0, 1, 0, device_scale, paint, paint != NULL ? paint->text : NULL, NULL);
}

/*
 * Tells the size an inline svg is drawn at when laid out at none
 * (page_svg_render's with width and height 0), and what the bitmap tells
 * of it, with no pixels.
 *
 * Returns 0, or EINVAL for an svg with no area.
 */
int
page_svg_measure(
	const struct dom_element *svg,
	const struct page_svg_paint *paint,
	struct img_bitmap *bitmap)
{
	return page_svg_measure_at(svg, 0, 0, paint, bitmap);
}

/* Tells the size and the description page_svg_render's bitmap has at a size (0 by 0: laid out at none), with no pixels. */
int
page_svg_measure_at(
	const struct dom_element *svg,
	int out_width,
	int out_height,
	const struct page_svg_paint *paint,
	struct img_bitmap *bitmap)
{
	struct svg_frame frame;
	int error;

	error = svg_size(svg, out_width, out_height, 0, 1, paint, &frame);
	if (error != 0)
		return error;
	memset(bitmap, 0, sizeof(*bitmap));
	bitmap->width = frame.pixel_width;
	bitmap->height = frame.pixel_height;
	bitmap->no_ratio = frame.no_size;
	bitmap->missing_sides = frame.missing_sides;
	bitmap->vector = 1;
	bitmap->has_natural = frame.natural_set;
	bitmap->natural_width = frame.natural_width;
	bitmap->natural_height = frame.natural_height;
	bitmap->view_ratio = frame.view_ratio;
	bitmap->box_ratio = frame.box_ratio;
	return 0;
}

/*
 * Brings the size a vector picture is shown at within the bounds of a drawing's bitmap.
 *
 * The ratio of the sides is kept, but for the rounding to whole pixels.
 *
 * Returns 1 when the size was larger than the bounds, else 0 (it is left as it was).
 */
int
page_svg_shown_size(
	int *width,
	int *height)
{
	float shrink;

	/* Leaves a size within the bounds as it is. */
	shrink = svg_shown_shrink((float)*width, (float)*height);
	if (shrink >= 1.0f)
		return 0;

	/* Rounds the sides down, so that the size is within the bounds itself. */
	*width = (int)((float)*width * shrink);
	*height = (int)((float)*height * shrink);

	/* Keeps a pixel of a side that is short beside the other. */
	if (*width < 1)
		*width = 1;
	if (*height < 1)
		*height = 1;

	/* Reports that the size was brought down. */
	return 1;
}

/* Tells whether an inline svg's picture is transparent at every size: 1 when none of its children is drawn, else 0. */
int
page_svg_draws_nothing(
	const struct dom_element *svg)
{
	return svg_draws_nothing(svg);
}

/*
 * Finds the SVG element drawn topmost at a point of an inline svg's
 * picture, the point in the pixels of the bitmap page_svg_render draws at
 * the same width and height: the last shape whose fill or stroke covers it (or the
 * outermost <use> that shape is drawn for), where the clip paths and the
 * clips of the nested viewports around it hold the point.  A mask and an
 * opacity hide nothing from a hit.  foreign is the foreignObject whose HTML
 * was hit at the point, or NULL: it is returned when it shows there, not cut
 * by a clip path around it, and no shape after it covers the point.  NULL
 * where no shape is.
 */
const struct dom_element *
page_svg_hit(
	const struct dom_element *svg,
	const struct dom_element *foreign,
	const struct page_svg_paint *paint,
	int width,
	int height,
	float x,
	float y)
{
	struct svg_run hit;
	float device_scale;

	memset(&hit, 0, sizeof(hit));
	hit.hit_mode = 1;
	hit.cover = foreign;
	hit.hit_x = x;
	hit.hit_y = y;
	device_scale = paint != NULL && paint->page != NULL && paint->page->device_scale > 0.0 ? (float)paint->page->device_scale : 1.0f;
	if (svg_render(svg, NULL, width, height, 0, 0, 0, device_scale, paint, paint != NULL ? paint->text : NULL, &hit) != 0)
		return NULL;
	return hit.hit;
}

/*
 * Finds the place among the texts of an inline svg's picture nearest a point
 * (as page_svg_hit takes it): the boundary before or after the character whose
 * cell the point is in or nearest to, by the half the point is on.  A text
 * that is not shown, and one drawn for a <use> or a clip path, has none; one
 * that opts out of the pointer has.  Returns 0 when the picture shows no text.
 */
int
page_svg_text_near(
	const struct dom_element *svg,
	const struct page_svg_paint *paint,
	int width,
	int height,
	float x,
	float y,
	struct dom_node **node,
	size_t *offset)
{
	struct svg_run hit;
	struct svg_text_near near;
	float device_scale;
	int error;

	/* The walk of page_svg_hit, its texts measured against the point on the way. */
	memset(&near, 0, sizeof(near));
	memset(&hit, 0, sizeof(hit));
	hit.hit_mode = 1;
	hit.hit_x = x;
	hit.hit_y = y;
	hit.near = &near;
	device_scale = 1.0f;
	if (paint->page != NULL && paint->page->device_scale > 0.0)
		device_scale = (float)paint->page->device_scale;
	error = svg_render(svg, NULL, width, height, 0, 0, 0, device_scale, paint, paint->text, &hit);
	if (error != 0 || !near.found)
		return 0;
	*node = (struct dom_node *)near.place.node;
	*offset = near.place.offset;

	/* Succeeded: a text is near. */
	return 1;
}

/*
 * Finds where an element inside an svg is in the svg's picture, drawn at a
 * width and height as page_svg_hit takes them.  Tells whether the element has
 * a place in the picture; place is filled when it has.
 */
int
page_svg_place(
	const struct dom_element *svg,
	const struct page_svg_paint *paint,
	int width,
	int height,
	const struct dom_element *element,
	struct page_svg_place *place)
{
	struct svg_run hit;
	float device_scale;

	/* The same walk as a hit test's, with no point to find: the element is looked for instead. */
	memset(&hit, 0, sizeof(hit));
	hit.hit_mode = 1;
	hit.find = element;
	hit.place = place;
	device_scale = paint != NULL && paint->page != NULL && paint->page->device_scale > 0.0 ? (float)paint->page->device_scale : 1.0f;
	if (svg_render(svg, NULL, width, height, 0, 0, 0, device_scale, paint, paint != NULL ? paint->text : NULL, &hit) != 0)
		return 0;

	/* Succeeded: whether the element has a place. */
	return hit.placed;
}

/*
 * Works out the matrices and the bounding box of an svg element or of one
 * inside it, in the svg's picture drawn as page_svg_place takes it.  An
 * element that is not drawn (under a definition or display: none) has its
 * matrices all the same; the box of one under display: none, or one a switch
 * does not choose, is zero.  Tells whether the element is in the picture;
 * place is filled when it is (rect only for one that is drawn).
 */
int
page_svg_geometry(
	const struct dom_element *svg,
	const struct page_svg_paint *paint,
	int width,
	int height,
	const struct dom_element *element,
	struct page_svg_place *place,
	struct bind_svg_chars *chars)
{
	struct svg_run hit;
	float device_scale;

	/* The walk of page_svg_place, which the matrices also come from. */
	memset(place, 0, sizeof(*place));
	memset(&hit, 0, sizeof(hit));
	hit.hit_mode = 1;
	hit.find = element;
	hit.place = place;
	hit.matrices = 1;
	hit.chars = chars;
	device_scale = paint != NULL && paint->page != NULL && paint->page->device_scale > 0.0 ? (float)paint->page->device_scale : 1.0f;
	if (svg_render(svg, NULL, width, height, 0, 0, 0, device_scale, paint, paint != NULL ? paint->text : NULL, &hit) != 0)
		return 0;

	/* Succeeded: whether the element was reached. */
	return place->known;
}

/*
 * Works out an svg's size and its transform from the viewBox to the bitmap:
 * out_width and out_height (not 0) are the size it is shown at, or the
 * attributes' and the viewBox's give it (page_svg_render, svg_render).
 * bounded is for a bitmap: one shown larger than a bitmap may be is drawn
 * smaller (svg_shown_shrink); a hit test and a recording have no pixels.
 *
 * Returns 0, or EINVAL for an svg with no area.
 */
static int
svg_size(
	const struct dom_element *svg,
	int out_width,
	int out_height,
	int stretch,
	int bounded,
	const struct page_svg_paint *paint,
	struct svg_frame *frame)
{
	struct wb_buffer buffer;
	struct svg_matrix matrix;
	const char *text;
	float box[4];
	float width;
	float height;
	float view_width;
	float view_height;
	float scale_x;
	float scale_y;
	float shift_x;
	float shift_y;
	float shrink;
	float fit_width;
	float fit_height;
	float ratio_x;
	float ratio_y;
	float natural_x;
	float natural_y;
	float stretch_x;
	float stretch_y;
	float zoom;
	int have_view;
	int no_size;
	int has_width;
	int has_height;
	int natural_set;
	int natural_width;
	int natural_height;
	int valid;
	int pixel_width;
	int pixel_height;
	int count;
	float root_font_size;

	/* The viewBox, when it has four numbers and a size. */
	have_view = 0;
	view_width = 0.0f;
	view_height = 0.0f;
	box[0] = 0.0f;
	box[1] = 0.0f;
	box[2] = 0.0f;
	box[3] = 0.0f;
	wb_buffer_init(&buffer);
	text = svg_attribute(svg, "viewBox", &buffer);
	if (text != NULL) {
		count = 0;
		while (count < 4 && svg_number(&text, &box[count]))
			count++;
		if (count == 4 && box[2] > 0.0f && box[3] > 0.0f) {
			have_view = 1;
			view_width = box[2];
			view_height = box[3];
		}
	}
	wb_buffer_release(&buffer);

	/* The size: the attributes' pixels (em of the root's font size), else the viewBox's, else the default object size. */
	root_font_size = svg_root_font_size(svg, paint);
	width = 0.0f;
	height = 0.0f;
	has_width = 0;
	has_height = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(svg, "width", &buffer);
	if (text != NULL) {
		width = svg_length(text, root_font_size, &valid);
		has_width = valid && width >= 0.0f;
		if (!valid)
			width = 0.0f;
	}
	wb_buffer_release(&buffer);
	wb_buffer_init(&buffer);
	text = svg_attribute(svg, "height", &buffer);
	if (text != NULL) {
		height = svg_length(text, root_font_size, &valid);
		has_height = valid && height >= 0.0f;
		if (!valid)
			height = 0.0f;
	}
	wb_buffer_release(&buffer);
	/* Without a viewBox, the attributes' sizes are the viewport the picture is drawn in before it is stretched to the size it is shown at. */
	natural_x = !have_view && has_width && width > 0.0f ? width : 0.0f;
	natural_y = !have_view && has_height && height > 0.0f ? height : 0.0f;
	/* With one of them zero the picture has no size to stretch from. */
	if ((has_width && width <= 0.0f) || (has_height && height <= 0.0f)) {
		natural_x = 0.0f;
		natural_y = 0.0f;
	}
	no_size = width <= 0.0f && height <= 0.0f && !have_view;
	natural_set = 0;
	natural_width = 0;
	natural_height = 0;
	if (!have_view && (has_width || has_height)) {
		/* Without a viewBox the attributes give the natural size (zero included), the default size the missing one; a zero or missing side leaves no ratio. */
		natural_set = 1;
		natural_width = has_width ? svg_side(width) : (int)SVG_DEFAULT_WIDTH;
		natural_height = has_height ? svg_side(height) : (int)SVG_DEFAULT_HEIGHT;
		no_size = !has_width || !has_height || width <= 0.0f || height <= 0.0f;
	} else if (!have_view) {
		natural_set = 1;
		natural_width = (int)SVG_DEFAULT_WIDTH;
		natural_height = (int)SVG_DEFAULT_HEIGHT;
	} else if (has_width && width <= 0.0f) {
		/* A viewBox with a width of zero: the natural width is zero, the height the attribute's (a zero height follows the viewBox's ratio instead). */
		natural_set = 1;
		natural_width = 0;
		natural_height = has_height && height > 0.0f ? svg_side(height) : (int)SVG_DEFAULT_HEIGHT;
	}
	if (width <= 0.0f && height <= 0.0f) {
		if (have_view) {
			width = view_width;
			height = view_height;
		} else {
			width = SVG_DEFAULT_WIDTH;
			height = SVG_DEFAULT_HEIGHT;
		}
	} else if (width <= 0.0f) {
		width = have_view ? height * view_width / view_height : SVG_DEFAULT_WIDTH;
		no_size = !have_view;
	} else if (height <= 0.0f) {
		height = have_view ? width / (view_width / view_height) : SVG_DEFAULT_HEIGHT;
		no_size = !have_view;
	}

	/*
	 * Drawn at the size it is shown at: with a viewBox that is the viewport (the
	 * viewBox meets it); without one, each side with a natural size is drawn at
	 * it and stretched to the size shown, as an image is, and a side without one
	 * is drawn at the size shown.  Only an image is stretched; an inline svg's
	 * viewport is the size shown, with one user unit one pixel.
	 */
	stretch_x = 1.0f;
	stretch_y = 1.0f;
	if (out_width > 0 && out_height > 0) {
		width = (float)out_width;
		height = (float)out_height;
		if (stretch && natural_x > 0.0f)
			stretch_x = width / natural_x;
		if (stretch && natural_y > 0.0f)
			stretch_y = height / natural_y;
	}

	/* An inline svg drawn under a zoom: a user unit is a CSS pixel, which the zoom makes larger (a viewBox already meets the size shown). */
	zoom = 1.0f;
	if (!stretch && out_width > 0 && out_height > 0 && paint != NULL && paint->style != NULL && paint->style->zoom_eff > 0.0f)
		zoom = paint->style->zoom_eff;

	/* A picture drawn larger for its box's transform to scale has units as much larger. */
	if (!stretch &&
	    out_width > 0 &&
	    out_height > 0 &&
	    paint != NULL &&
	    paint->magnify > 0.0f)
		zoom *= paint->magnify;

	/* A size larger than a bitmap's bound is scaled down, keeping the ratio. */
	shrink = 1.0f;
	if (out_width <= 0 && width > (float)SVG_SIDE_MAX)
		shrink = (float)SVG_SIDE_MAX / width;
	if (out_width <= 0 && height * shrink > (float)SVG_SIDE_MAX)
		shrink = (float)SVG_SIDE_MAX / height;
	if (bounded && out_width > 0 && out_height > 0)
		shrink = svg_shown_shrink(width, height);

	/* A picture its attributes size, drawn smaller than that, keeps that size as its natural one (a sprite's offsets are in it). */
	if (out_width <= 0 && shrink < 1.0f && !natural_set && has_width && has_height) {
		natural_set = 1;
		natural_width = svg_side(width);
		natural_height = svg_side(height);
	}
	fit_width = width;
	fit_height = height;
	frame->shown_width = fit_width;
	frame->shown_height = fit_height;
	width *= shrink;
	height *= shrink;
	pixel_width = svg_side(width);
	pixel_height = svg_side(height);
	if (shrink < 1.0f) {
		if (pixel_width < 1 && fit_width > 0.0f)
			pixel_width = 1;
		if (pixel_height < 1 && fit_height > 0.0f)
			pixel_height = 1;
	}
	if (pixel_width < 1 || pixel_height < 1)
		return EINVAL;

	/*
	 * One shown larger than its bitmap is laid out at the size shown, and each
	 * side of that is scaled to the bitmap's whole pixels: fitted to the bitmap
	 * itself, whose ratio the rounding moved, it would leave gaps at the edges
	 * that the stretching widens.  Any other is laid out in its bitmap.
	 */
	if (out_width > 0 && shrink < 1.0f) {
		ratio_x = (float)pixel_width / fit_width;
		ratio_y = (float)pixel_height / fit_height;
		width = (float)pixel_width;
		height = (float)pixel_height;
		scale_x = ratio_x * stretch_x * zoom;
		scale_y = ratio_y * stretch_y * zoom;
	} else {
		fit_width = (float)pixel_width;
		fit_height = (float)pixel_height;
		ratio_x = 1.0f;
		ratio_y = 1.0f;
		scale_x = shrink * stretch_x * zoom;
		scale_y = shrink * stretch_y * zoom;
	}

	/* The transform from the viewBox to the bitmap, by preserveAspectRatio. */
	matrix.a = 1.0f;
	matrix.b = 0.0f;
	matrix.c = 0.0f;
	matrix.d = 1.0f;
	matrix.e = 0.0f;
	matrix.f = 0.0f;
	shift_x = 0.0f;
	shift_y = 0.0f;
	if (have_view) {
		struct svg_aspect aspect;
		struct svg_matrix fit;

		svg_aspect_read(svg, &aspect);
		svg_view_box_matrix(box, fit_width, fit_height, &aspect, &fit);
		scale_x = fit.a * ratio_x;
		scale_y = fit.d * ratio_y;
		shift_x = fit.e * ratio_x;
		shift_y = fit.f * ratio_y;
	}
	frame->view_width = have_view ? view_width : width / scale_x;
	frame->view_height = have_view ? view_height : height / scale_y;
	matrix.a = scale_x;
	matrix.d = scale_y;
	matrix.e = shift_x;
	matrix.f = shift_y;
	frame->pixel_width = pixel_width;
	frame->pixel_height = pixel_height;
	frame->matrix = matrix;
	frame->no_size = no_size;
	frame->missing_sides = 0;
	if (!have_view && !has_width)
		frame->missing_sides |= IMG_NO_WIDTH;
	if (!have_view && !has_height)
		frame->missing_sides |= IMG_NO_HEIGHT;
	frame->natural_set = natural_set;
	frame->natural_width = natural_width;
	frame->natural_height = natural_height;
	frame->box_ratio = have_view ? view_width / view_height : 0.0f;
	frame->view_ratio = have_view && !has_width && !has_height ? view_width / view_height : 0.0f;
	return 0;
}

/*
 * Sets up what a drawing of an svg starts from: the run's styling (the page's
 * engine and the root's own style, with scratch styles the caller frees), and
 * the root's style (the initial one, the page's settled color, fill and
 * stroke, and the presentation attributes of the root itself).
 */
static void
svg_style_start(
	const struct dom_element *svg,
	const struct page_svg_paint *paint,
	int stretch,
	struct svg_run *run,
	struct svg_style *style)
{
	/* The documents a use may name by URL, and the document's web fonts. */
	if (paint != NULL) {
		run->page = paint->page;
		run->font_scope = paint->font_scope;
	}

	/* The SVG elements are styled by the page's engine, from the root's own style. */
	if (paint != NULL && paint->css != NULL && paint->style != NULL) {
		run->css = paint->css;
		run->root_style = paint->style;
		run->root = svg;
		run->scratch = malloc(2U * sizeof(*run->scratch));
	}

	/* The initial style: black fill, opaque. */
	style->fill = 0xff000000U;
	style->fill_none = 0;
	style->fill_opacity = 1.0f;
	style->opacity = 1.0f;
	style->rule = SVG_NONZERO;
	style->clip_rule = SVG_NONZERO;
	style->stroke = 0xff000000U;
	style->stroke_none = 1;
	style->stroke_width = 1.0f;
	style->stroke_opacity = 1.0f;
	style->stroke_cap = 0;
	style->stroke_join = 0;
	style->stroke_miterlimit = 4.0f;
	style->dash_count = 0;
	style->dash_offset = 0.0f;
	style->color = 0xff000000U;
	style->fill_current = 0;
	style->stroke_current = 0;
	style->font_size = 16.0f;
	style->font_weight = 400;
	style->geometry_zoom = 0.0f;
	style->monospace = 0;
	style->anchor = 0;
	style->baseline = SVG_BASELINE_AUTO;
	style->align = SVG_BASELINE_AUTO;
	style->invisible = 0;
	style->pointer = CSS_POINTER_AUTO;
	style->fill_ref[0] = '\0';
	style->stroke_ref[0] = '\0';
	style->marker_start[0] = '\0';
	style->marker_mid[0] = '\0';
	style->marker_end[0] = '\0';
	style->fill_fallback = 0;
	style->stroke_fallback = 0;
	style->css = run->scratch != NULL ? run->root_style : NULL;
	style->language = CSS_LANGUAGE_DEFAULT;

	/* The page's CSS has settled the root's color, fill and stroke; the rest of its presentation attributes are read here. */
	if (paint != NULL) {
		int hidden_root;

		style->color = paint->color;
		style->fill = paint->fill;
		style->fill_none = paint->fill_kind == CSS_PAINT_NONE;
		style->fill_current = paint->fill_kind == CSS_PAINT_CURRENT;
		style->stroke = paint->stroke;
		style->stroke_none = paint->stroke_kind == CSS_PAINT_NONE;
		style->stroke_current = paint->stroke_kind == CSS_PAINT_CURRENT;
		if (paint->font_size > 0.0f)
			style->font_size = paint->font_size;
		if (paint->font_weight > 0)
			style->font_weight = paint->font_weight;
		style->monospace = paint->monospace;
		hidden_root = 0;
		svg_style_read(svg, style, &hidden_root, 1);

		/* An image's root opacity is its computed one. */
		if (stretch && paint->style != NULL)
			style->opacity = paint->style->opacity;
	} else {
		int hidden_root;

		/* An image's root is read in full. */
		hidden_root = 0;
		svg_style_read(svg, style, &hidden_root, 0);
	}
}

/*
 * Draws an svg into a bitmap (page_svg_render), or with a hit test's run finds what is drawn at its point (page_svg_hit).
 * Drawn at another size with stretch, a picture with no viewBox is stretched from its own size, as an image is.
 * dashed is whether its strokes are drawn in their dashes (svg_image_dashed).
 */
static int
svg_render(
	const struct dom_element *svg,
	struct img_bitmap *bitmap,
	int out_width,
	int out_height,
	int stretch,
	int dashed,
	int exact,
	float device_scale,
	const struct page_svg_paint *paint,
	struct text_system *text_system,
	struct svg_run *hit)
{
	struct svg_canvas canvas;
	struct svg_run run;
	struct svg_frame frame;
	struct svg_matrix matrix;
	struct svg_matrix clip_matrix;
	struct svg_style style;
	struct svg_canvas root_layer;
	struct svg_canvas root_mask;
	struct svg_shape root_outline;
	const struct dom_element *root_clip;
	const struct css_shape *root_shape;
	enum svg_rule root_rule;
	float css_width;
	float css_height;
	float saved_width;
	float saved_height;
	int root_unknown;
	int standalone;
	int no_size;
	int natural_set;
	int natural_width;
	int natural_height;
	int pixel_width;
	int pixel_height;
	int row;
	int column;
	int has_ink;
	int bounded;
	int error;
	size_t index;
	float root_opacity;

	/* A drawing is held within a bitmap's bounds, unless exactly its size is asked for; a hit test draws nothing. */
	bounded = 1;
	if (hit != NULL || exact)
		bounded = 0;

	/* The size and the transform. */
	error = svg_size(svg, out_width, out_height, stretch, bounded, paint, &frame);
	if (error != 0)
		return error;
	pixel_width = frame.pixel_width;
	pixel_height = frame.pixel_height;
	matrix = frame.matrix;
	no_size = frame.no_size;
	natural_set = frame.natural_set;
	natural_width = frame.natural_width;
	natural_height = frame.natural_height;
	svg_view_width = frame.view_width;
	svg_view_height = frame.view_height;

	/* A picture of nothing (its children only define or describe): the bitmap is transparent, with no canvas drawn. */
	if (hit == NULL && svg_draws_nothing(svg)) {
		error = img_bitmap_create(bitmap, pixel_width, pixel_height);
		if (error != 0)
			return error;
		bitmap->no_ratio = no_size;
		bitmap->missing_sides = frame.missing_sides;
		bitmap->vector = 1;
		bitmap->blank = 1;
		bitmap->has_natural = natural_set;
		bitmap->natural_width = natural_width;
		bitmap->natural_height = natural_height;
		bitmap->view_ratio = frame.view_ratio;
		bitmap->box_ratio = frame.box_ratio;
		return 0;
	}

	/* The canvas: transparent (a hit test's has no pixels). */
	memset(&run, 0, sizeof(run));
	if (hit != NULL)
		run = *hit;
	run.text = text_system;
	run.dashed = dashed;
	canvas.run = &run;
	canvas.width = pixel_width;
	canvas.height = pixel_height;
	canvas.top = pixel_height;
	canvas.bottom = 0;
	canvas.left = pixel_width;
	canvas.right = 0;
	canvas.pixels = NULL;
	canvas.coverage = NULL;
	canvas.sink = &svg_sink_cpu;
	canvas.record = NULL;
	canvas.frame = 0;
	if (hit == NULL) {
		canvas.pixels = calloc((size_t)pixel_width * (size_t)pixel_height * 4U, sizeof(float));
		canvas.coverage = calloc((size_t)pixel_width + 2U, sizeof(float));
		if (canvas.pixels == NULL || canvas.coverage == NULL) {
			free(canvas.pixels);
			free(canvas.coverage);
			return ENOMEM;
		}
	}

	svg_style_start(svg, paint, stretch, &run, &style);

	/* An image has no page to fetch pictures with, but may hold some itself (without room, they are not drawn). */
	if (stretch && hit == NULL && run.page == NULL)
		run.embedded = calloc(1, sizeof(*run.embedded));

	/* The children, in document order; the root's opacity (an image's) fades the whole picture at the end (a hit test's is not faded). */
	root_opacity = style.opacity;
	style.opacity = 1.0f;
	if (root_opacity > 0.0f || hit != NULL) {
		run.root = svg;
		standalone = svg->node.document != NULL && svg->node.parent == &svg->node.document->node;
		root_clip = NULL;
		root_shape = NULL;
		if (hit == NULL && (stretch || standalone)) {
			root_clip = svg_effect_of(&run, svg, style.css, "clip-path", "clipPath");
			if (stretch && root_clip == NULL && style.css != NULL && style.css->clip_url == NULL)
				root_shape = style.css->clip_shape;
		}
		if ((root_clip != NULL || root_shape != NULL) && svg_layers_allowed(&canvas, 2)) {
			/* Root clip-path resolves in the shown CSS-pixel box, scaled to bitmap pixels. */
			if (device_scale <= 0.0f)
				device_scale = 1.0f;
			css_width = out_width > 0 && out_height > 0 ? frame.shown_width / device_scale : frame.shown_width;
			css_height = out_width > 0 && out_height > 0 ? frame.shown_height / device_scale : frame.shown_height;
			if (!(css_width > 0.0f))
				css_width = (float)pixel_width;
			if (!(css_height > 0.0f))
				css_height = (float)pixel_height;
			clip_matrix.a = (float)pixel_width / css_width;
			clip_matrix.b = 0.0f;
			clip_matrix.c = 0.0f;
			clip_matrix.d = (float)pixel_height / css_height;
			clip_matrix.e = 0.0f;
			clip_matrix.f = 0.0f;

			error = canvas.sink->apart(&root_layer, &canvas);
			if (error == 0) {
				error = canvas.sink->apart(&root_mask, &canvas);
				if (error != 0)
					canvas.sink->drop(&root_layer);
			}
			if (error == 0) {
				/* Builds the root clip mask first so content that exhausts visit limits does not empty the mask. */
				saved_width = svg_view_width;
				saved_height = svg_view_height;
				svg_view_width = css_width;
				svg_view_height = css_height;
				run.root_clip_box = 1;
				run.root_box[0] = 0.0f;
				run.root_box[1] = 0.0f;
				run.root_box[2] = css_width;
				run.root_box[3] = css_height;
				run.box_unknown = 0;
				if (root_clip != NULL) {
					error = svg_clip_content(&root_mask, root_clip, svg, &clip_matrix, &style, 0);
				} else if (root_shape != NULL) {
					memset(&root_outline, 0, sizeof(root_outline));
					error = svg_clip_shape_build(&run, svg, &style, root_shape, &clip_matrix, &root_outline, &root_rule);
					if (error == 0 && !run.box_unknown && root_outline.count > 0U)
						error = svg_fill(&root_mask, &root_outline, 0xffffffffU, 1.0f, root_rule);
					free(root_outline.points);
				}
				root_unknown = run.box_unknown;
				run.root_clip_box = 0;
				svg_view_width = saved_width;
				svg_view_height = saved_height;
				if (error == 0)
					error = svg_walk(&root_layer, &svg->node, &matrix, &style, 0);
				if (error == 0)
					error = canvas.sink->join(&canvas, &root_layer, root_unknown ? NULL : &root_mask, 1.0f, 0);
				canvas.sink->drop(&root_layer);
				canvas.sink->drop(&root_mask);
			}
		} else if (run.find != NULL) {
			error = svg_find_place(&canvas, svg, &matrix, &style);
		} else {
			error = svg_walk(&canvas, &svg->node, &matrix, &style, 0);
		}
	} else {
		error = 0;
	}
	free(run.scratch);
	run.scratch = NULL;
	svg_embedded_free(run.embedded);
	run.embedded = NULL;
	svg_tiles_free(&run);
	while (run.spare_count > 0) {
		run.spare_count--;
		free(run.spare_pixels[run.spare_count]);
		free(run.spare_coverage[run.spare_count]);
	}
	if (hit != NULL) {
		hit->hit = run.hit;
		hit->placed = run.placed;
		return error;
	}
	if (error != 0) {
		free(canvas.pixels);
		free(canvas.coverage);
		return error;
	}

	/* The bitmap, straight alpha. */
	error = img_bitmap_create(bitmap, pixel_width, pixel_height);
	if (error != 0) {
		free(canvas.pixels);
		free(canvas.coverage);
		return error;
	}
	bitmap->no_ratio = no_size;
	bitmap->missing_sides = frame.missing_sides;
	bitmap->vector = 1;
	bitmap->has_natural = natural_set;
	bitmap->natural_width = natural_width;
	bitmap->natural_height = natural_height;
	bitmap->view_ratio = frame.view_ratio;
	bitmap->box_ratio = frame.box_ratio;
	/* Only the rows and columns drawn on: the others stay as the new bitmap is, transparent. */
	has_ink = 0;
	for (row = canvas.top; row < canvas.bottom; row++) {
		for (column = canvas.left; column < canvas.right; column++) {
			float *pixel;
			float alpha;
			uint32_t red;
			uint32_t green;
			uint32_t blue;
			uint32_t alpha_byte;

			/* Un-premultiplies one pixel. */
			index = ((size_t)row * (size_t)pixel_width + (size_t)column) * 4U;
			pixel = &canvas.pixels[index];
			alpha = pixel[3];
			if (alpha <= 0.0f) {
				bitmap->pixels[(size_t)row * (size_t)pixel_width + (size_t)column] = 0U;
				continue;
			}
			if (alpha > 1.0f)
				alpha = 1.0f;
			red = (uint32_t)(pixel[0] / alpha * 255.0f + 0.5f);
			green = (uint32_t)(pixel[1] / alpha * 255.0f + 0.5f);
			blue = (uint32_t)(pixel[2] / alpha * 255.0f + 0.5f);
			if (red > 255U)
				red = 255U;
			if (green > 255U)
				green = 255U;
			if (blue > 255U)
				blue = 255U;
			alpha_byte = (uint32_t)(alpha * root_opacity * 255.0f + 0.5f);
			if (alpha_byte != 0U)
				has_ink = 1;
			bitmap->pixels[(size_t)row * (size_t)pixel_width + (size_t)column] = (alpha_byte << 24) | (red << 16) | (green << 8) | blue;
		}
	}

	/* Marks vector bitmaps where no pixel received non-zero alpha. */
	if (!has_ink)
		bitmap->blank = 1;

	/* Succeeded: the bitmap has the picture. */
	free(canvas.pixels);
	free(canvas.coverage);
	return 0;
}

/* Finds the child of a <switch> it draws: the first SVG element whose conditional processing attributes hold; NULL for none. */
static const struct dom_node *
svg_switch_choice(
	const struct dom_node *node)
{
	const struct dom_node *child;
	const struct dom_element *element;
	struct wb_buffer first;
	struct wb_buffer second;
	const char *extensions;
	const char *language;
	int holds;

	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)child;
		if (element->ns != DOM_NS_SVG)
			continue;
		wb_buffer_init(&first);
		wb_buffer_init(&second);
		extensions = svg_attribute(element, "requiredExtensions", &first);
		language = svg_attribute(element, "systemLanguage", &second);
		holds = svg_conditions_hold(extensions, language);
		wb_buffer_release(&first);
		wb_buffer_release(&second);
		if (holds)
			return child;
	}
	return NULL;
}

/* Tells whether an SVG element is never drawn where it stands: a definition, an element that only describes, or a foreignObject (its HTML has boxes of its own). */
static int
svg_never_drawn(
	const struct dom_element *element)
{
	return svg_name_is(element, "defs") ||
	    svg_name_is(element, "clipPath") ||
	    svg_name_is(element, "mask") ||
	    svg_name_is(element, "linearGradient") ||
	    svg_name_is(element, "radialGradient") ||
	    svg_name_is(element, "filter") ||
	    svg_name_is(element, "style") ||
	    svg_name_is(element, "title") ||
	    svg_name_is(element, "desc") ||
	    svg_name_is(element, "symbol") ||
	    svg_name_is(element, "pattern") ||
	    svg_name_is(element, "marker") ||
	    svg_name_is(element, "foreignObject");
}

/* Tells whether an SVG element is a basic shape or text allowed as clipPath geometry. */
static int
svg_clip_geometry_element(
	const struct dom_element *element)
{
	int is_match;

	/* Checks basic shapes and text elements per CSS Masking 1. */
	is_match = svg_name_is(element, "rect");
	if (is_match)
		return 1;
	is_match = svg_name_is(element, "circle");
	if (is_match)
		return 1;
	is_match = svg_name_is(element, "ellipse");
	if (is_match)
		return 1;
	is_match = svg_name_is(element, "line");
	if (is_match)
		return 1;
	is_match = svg_name_is(element, "path");
	if (is_match)
		return 1;
	is_match = svg_name_is(element, "polygon");
	if (is_match)
		return 1;
	is_match = svg_name_is(element, "polyline");
	if (is_match)
		return 1;
	is_match = svg_name_is(element, "text");
	if (is_match)
		return 1;

	/* Any other element is ignored as clipPath geometry. */
	return 0;
}

/*
 * Tells whether drawing an <svg> draws nothing: none of its children is an SVG
 * element that svg_walk draws (a sprite sheet's svg holds only its <defs> or
 * <symbol> elements, which <use> elsewhere draws).
 */
static int
svg_draws_nothing(
	const struct dom_element *svg)
{
	const struct dom_node *child;
	const struct dom_element *element;

	for (child = svg->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)child;
		if (element->ns == DOM_NS_SVG && !svg_never_drawn(element))
			return 0;
	}
	return 1;
}

/* Draws the children of a node, each with the transform and style it brings. */
static int
svg_walk(
	struct svg_canvas *canvas,
	const struct dom_node *node,
	const struct svg_matrix *parent,
	const struct svg_style *inherited,
	int depth)
{
	const struct dom_node *child;
	const struct dom_node *only;
	const struct dom_element *element;
	struct svg_matrix local;
	struct svg_matrix matrix;
	struct svg_style style;
	const struct dom_element *clip;
	const struct dom_element *mask;
	const struct css_shape *clip_shape;
	const struct css_style *computed;
	struct css_style *copy;
	struct svg_filter_use filter_store;
	const struct svg_filter_use *filter;
	struct svg_canvas layer;
	struct svg_canvas *target;
	float box[4];
	int boxed;
	int hidden;
	int covered;
	int clip_child;
	int is_use;
	int blend;
	int isolate;
	int allowed;
	int error;

	/* Nested too deep draws nothing more. */
	if (depth > SVG_DEPTH)
		return 0;

	/* A switch draws its first child whose conditional processing attributes hold, and no other. */
	only = NULL;
	if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG && svg_name_is((const struct dom_element *)node, "switch")) {
		only = svg_switch_choice(node);
		if (only == NULL)
			return 0;
	}

	/* The computed style of a child drawn for a <use>, made when first needed (it lasts while the child is drawn). */
	copy = NULL;
	error = 0;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		if (only != NULL && child != only)
			continue;
		element = (const struct dom_element *)child;
		if (element->ns != DOM_NS_SVG)
			continue;

		/* A picture visits only so many elements. */
		if (!svg_visit(canvas->run))
			break;

		/* What is not drawn: definitions and the elements that only describe (but the foreignObject a cover is of). */
		covered = element == canvas->run->cover && canvas->run->use_count == 0;
		if (!covered && svg_never_drawn(element))
			continue;
		if (canvas->run->use_count >= SVG_USE_DEPTH && svg_name_is(element, "use"))
			continue;

		/* A clipPath accepts only basic shapes, text, and use elements directly referencing them. */
		if (canvas->run->clip_count > canvas->run->mask_count) {
			clip_child = svg_clip_geometry_element(element);
			is_use = svg_name_is(element, "use");
			if (!clip_child && !is_use)
				continue;
		}

		/* Its style over the inherited. */
		style = *inherited;
		/* Its opacity is its own: the inherited one is applied with it. */
		style.opacity = 1.0f;
		style.geometry_zoom = 0.0f;
		hidden = 0;
		svg_style_read(element, &style, &hidden, 0);
		computed = svg_css_of(canvas->run, element, inherited->css, &copy, &style.css);
		if (computed != NULL) {
			svg_css_apply(&style, element->node.document, computed, &hidden);
			style.opacity = computed->opacity;
		}

		/* The foreignObject of a cover is painted whole: its opacity and visibility are its box's own. */
		if (covered) {
			style.opacity = 1.0f;
			hidden = 0;
		}
		if (hidden)
			continue;
		svg_style_clip(canvas->run, &style);

		/* Its filter, taken while the computed style is still its own. */
		filter = svg_filter_of(canvas->run, element, computed, &filter_store);

		/* Its transform, composed after the parent's. */
		matrix = *parent;
		if (svg_transform_of(element, computed, style.font_size, &local))
			svg_matrix_multiply(&matrix, parent, &local);

		/* A clip path and a mask (clip-path="url(#id)", mask="url(#id)", or the properties) cover what the element draws. */
		clip = svg_effect_of(canvas->run, element, computed, "clip-path", "clipPath");
		mask = svg_effect_of(canvas->run, element, computed, "mask", "mask");
		clip_shape = clip == NULL && computed != NULL && computed->clip_url == NULL ? computed->clip_shape : NULL;

		/* A clip path takes only the geometry of its content, so masks do not apply there. */
		if (canvas->run->clip_count > canvas->run->mask_count)
			mask = NULL;

		/* Nor does a mask with content in the units of the box, where there is no box to take them from. */
		if (mask != NULL) {
			boxed = svg_mask_boxed(mask, "maskContentUnits", 0);
			if (boxed) {
				error = svg_reference_box(canvas->run, element, &style, 0, box, &boxed);
				if (error != 0)
					break;
				if (!boxed || canvas->run->box_unknown)
					mask = NULL;
			}
		}
		/* mix-blend-mode and isolation draw it (faded, clipped, masked and filtered) on a layer of its own. */
		blend = 0;
		isolate = 0;
		if (computed != NULL && canvas->run->clip_count <= canvas->run->mask_count) {
			blend = computed->mix_blend_mode;
			isolate = computed->isolation;
		}
		target = canvas;
		if (blend != 0 || isolate != 0) {
			allowed = svg_layers_allowed(canvas, 1);
			if (allowed) {
				error = canvas->sink->apart(&layer, canvas);
				if (error != 0)
					break;
				target = &layer;
			}
		}
		error = svg_draw_faded(target, element, NULL, clip, clip_shape, mask, &matrix, &style, filter, inherited->opacity, depth);

		/* The layer goes onto the canvas by the blend. */
		if (target == &layer) {
			if (error == 0)
				error = canvas->sink->join(canvas, &layer, NULL, 1.0f, blend);
			canvas->sink->drop(&layer);
		}
		if (error != 0)
			break;
	}

	/* The children are drawn, or the error. */
	free(copy);
	return error;
}

/*
 * Finds where an element of a picture is, without drawing: the elements from
 * the svg down to it are styled and transformed as the picture's walk does,
 * and its bounding box is mapped to the picture's pixels.  run->placed is set,
 * with run->place filled, when the element has a place in the picture: one
 * that is never drawn, one under display: none and one a switch does not
 * choose have none.  With run->matrices set, the element is reached all the
 * same and run->place also gets its matrices (page_svg_geometry); the svg
 * itself may be asked for then.
 */
static int
svg_find_place(
	struct svg_canvas *canvas,
	const struct dom_element *svg,
	const struct svg_matrix *matrix,
	const struct svg_style *style)
{
	const struct dom_element *chain[SVG_DEPTH];
	const struct dom_element *element;
	const struct dom_element *holder;
	const struct dom_node *up;
	const struct dom_node *chosen;
	const struct css_style *computed;
	struct css_style *copy;
	struct svg_run *run;
	struct svg_style current;
	struct svg_style next;
	struct svg_matrix placed;
	struct svg_matrix near;
	struct svg_matrix step;
	float rect[4];
	float box[4];
	float corner_x;
	float corner_y;
	float mapped_x;
	float mapped_y;
	float left;
	float top;
	float right;
	float bottom;
	float saved_width;
	float saved_height;
	float inner_width;
	float inner_height;
	int count;
	int index;
	int corner;
	int hidden;
	int found;
	int skipped;
	int viewport;
	int drawn;
	int gone;
	int nested;
	int error;

	/* The svg asked for itself: the box of what it draws, and its own transform from the viewBox. */
	run = canvas->run;
	if (run->matrices && run->find == svg) {
		found = 0;
		error = svg_reference_box(run, svg, style, 0, box, &found);
		if (error != 0)
			return error;
		if (!found || run->box_unknown)
			memset(box, 0, sizeof(box));
		memcpy(run->place->box, box, sizeof(box));
		svg_matrix_give(matrix, run->place->placed);
		svg_matrix_give(matrix, run->place->near);
		run->place->known = 1;
		return 0;
	}

	/* The elements from the one looked for up to the svg, which is not among them. */
	count = 0;
	for (up = &run->find->node; up != NULL && up != &svg->node; up = up->parent) {
		if (up->type != DOM_ELEMENT || count >= SVG_DEPTH)
			return 0;
		element = (const struct dom_element *)up;
		if (element->ns != DOM_NS_SVG)
			return 0;
		chain[count] = element;
		count++;
	}
	if (up == NULL || count == 0)
		return 0;

	/* Down from the svg, each element styled and transformed over its parent. */
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	current = *style;
	placed = *matrix;
	near = *matrix;
	nested = 0;
	drawn = 1;
	gone = 0;
	holder = svg;
	copy = NULL;
	for (index = count - 1; index >= 0; index--) {
		element = chain[index];

		/* Nothing inside what is never drawn has a place; the foreignObject looked for has its own. */
		skipped = svg_never_drawn(element);
		if (skipped && !(index == 0 && svg_name_is(element, "foreignObject"))) {
			if (!run->matrices)
				break;
			drawn = 0;
		}
		if (svg_name_is(holder, "switch")) {
			chosen = svg_switch_choice(&holder->node);
			if (chosen != &element->node) {
				if (!run->matrices)
					break;
				drawn = 0;
				gone = 1;
			}
		}

		/* Its style over its parent's, as the picture's walk makes it. */
		next = current;
		next.opacity = 1.0f;
		next.geometry_zoom = 0.0f;
		hidden = 0;
		svg_style_read(element, &next, &hidden, 0);
		computed = svg_css_of(run, element, current.css, &copy, &next.css);
		if (computed != NULL)
			svg_css_apply(&next, element->node.document, computed, &hidden);
		if (hidden) {
			if (!run->matrices)
				break;
			drawn = 0;
			gone = 1;
		}
		if (svg_transform_of(element, computed, next.font_size, &step)) {
			svg_matrix_multiply(&placed, &placed, &step);
			svg_matrix_multiply(&near, &near, &step);
		}
		current = next;
		holder = element;

		/* A nested svg around the element moves it into its own viewport. */
		if (index > 0 && svg_name_is(element, "svg")) {
			viewport = svg_viewport_transform(element, NULL, current.font_size, rect, &step, &inner_width, &inner_height);
			if (!viewport) {
				if (!run->matrices)
					break;
				drawn = 0;
				gone = 1;
				continue;
			}
			svg_matrix_multiply(&placed, &placed, &step);
			/* The nearest viewport of what is inside is this one: its transform starts near again. */
			near = step;
			nested = 1;
			svg_view_width = inner_width;
			svg_view_height = inner_height;
		}
	}

	/* The element itself was reached: its box in its own space, or a point at its origin with no box. */
	error = 0;
	if (index < 0) {
		element = chain[0];
		run->place->view[0] = svg_view_width;
		run->place->view[1] = svg_view_height;
		found = 0;
		error = svg_reference_box(run, element, &current, 0, box, &found);

		/* The matrices are the element's own space; a nested svg's includes its viewport. */
		if (run->matrices) {
			struct svg_matrix own_placed;
			struct svg_matrix own_near;

			own_placed = placed;
			own_near = near;
			if (svg_name_is(element, "svg") &&
			    svg_viewport_transform(element, NULL, current.font_size, rect, &step, &inner_width, &inner_height)) {
				svg_matrix_multiply(&own_placed, &placed, &step);
				svg_matrix_multiply(&own_near, &near, &step);
			}
			svg_matrix_give(&own_placed, run->place->placed);
			svg_matrix_give(&own_near, run->place->near);
			run->place->nested = nested;
			run->place->known = 1;
		}

		if (!found || run->box_unknown) {
			svg_empty_box(element, &current, box);
		} else if (svg_name_is(element, "use")) {
			/* A use's own x and y move what it draws, which its box as asked for leaves out. */
			box[0] += svg_geometry_of(element, &current, SVG_GEOMETRY_X, 0.0f);
			box[1] += svg_geometry_of(element, &current, SVG_GEOMETRY_Y, 0.0f);
		} else if (svg_name_is(element, "svg")) {
			/* A nested svg's box is in its own inner space. */
			viewport = svg_viewport_transform(element, NULL, current.font_size, rect, &step, &inner_width, &inner_height);
			if (viewport)
				svg_matrix_multiply(&placed, &placed, &step);
		}

		/* The rectangle around the box's corners in the picture's pixels. */
		left = 0.0f;
		top = 0.0f;
		right = 0.0f;
		bottom = 0.0f;
		for (corner = 0; corner < 4; corner++) {
			corner_x = box[0] + (corner % 2 != 0 ? box[2] : 0.0f);
			corner_y = box[1] + (corner >= 2 ? box[3] : 0.0f);
			mapped_x = placed.a * corner_x + placed.c * corner_y + placed.e;
			mapped_y = placed.b * corner_x + placed.d * corner_y + placed.f;
			if (corner == 0 || mapped_x < left)
				left = mapped_x;
			if (corner == 0 || mapped_y < top)
				top = mapped_y;
			if (corner == 0 || mapped_x > right)
				right = mapped_x;
			if (corner == 0 || mapped_y > bottom)
				bottom = mapped_y;
		}
		run->place->rect[0] = left;
		run->place->rect[1] = top;
		run->place->rect[2] = right - left;
		run->place->rect[3] = bottom - top;
		memcpy(run->place->box, box, sizeof(box));
		if (gone)
			memset(run->place->box, 0, sizeof(run->place->box));
		/* An element that is not shown has no characters either. */
		if (gone && run->chars != NULL) {
			run->chars->count = 0U;
			run->chars->first = 0U;
			run->chars->last = 0U;
		}
		if (drawn)
			run->placed = 1;
	}

	/* The viewport and the copied style go. */
	svg_view_width = saved_width;
	svg_view_height = saved_height;
	free(copy);
	if (error != 0)
		return error;

	/* Succeeded: the place was found, or the element has none. */
	return 0;
}

/* Gives a matrix as six numbers (a, b, c, d, e, f). */
static void
svg_matrix_give(
	const struct svg_matrix *matrix,
	float values[6])
{
	values[0] = matrix->a;
	values[1] = matrix->b;
	values[2] = matrix->c;
	values[3] = matrix->d;
	values[4] = matrix->e;
	values[5] = matrix->f;
}

/*
 * Gives the bounding box of an element that draws no outline: a rect, a circle
 * or an ellipse of no size is where its lengths put it; anything else (an empty
 * group, an image not come yet) is a point at its origin.
 */
static void
svg_empty_box(
	const struct dom_element *element,
	const struct svg_style *style,
	float box[4])
{
	float rx;
	float ry;

	/* A point at the origin, unless the element is a shape. */
	box[0] = 0.0f;
	box[1] = 0.0f;
	box[2] = 0.0f;
	box[3] = 0.0f;
	if (svg_name_is(element, "rect")) {
		box[0] = svg_geometry_of(element, style, SVG_GEOMETRY_X, 0.0f);
		box[1] = svg_geometry_of(element, style, SVG_GEOMETRY_Y, 0.0f);
		box[2] = fmaxf(svg_geometry_of(element, style, SVG_GEOMETRY_WIDTH, 0.0f), 0.0f);
		box[3] = fmaxf(svg_geometry_of(element, style, SVG_GEOMETRY_HEIGHT, 0.0f), 0.0f);
		return;
	}
	if (svg_name_is(element, "circle")) {
		rx = fmaxf(svg_geometry_of(element, style, SVG_GEOMETRY_R, 0.0f), 0.0f);
		ry = rx;
	} else if (svg_name_is(element, "ellipse")) {
		rx = svg_geometry_of(element, style, SVG_GEOMETRY_RX, -1.0f);
		ry = svg_geometry_of(element, style, SVG_GEOMETRY_RY, -1.0f);
		if (rx < 0.0f)
			rx = ry;
		if (ry < 0.0f)
			ry = rx;
		rx = fmaxf(rx, 0.0f);
		ry = fmaxf(ry, 0.0f);
	} else {
		return;
	}
	box[0] = svg_geometry_of(element, style, SVG_GEOMETRY_CX, 0.0f) - rx;
	box[1] = svg_geometry_of(element, style, SVG_GEOMETRY_CY, 0.0f) - ry;
	box[2] = 2.0f * rx;
	box[3] = 2.0f * ry;
}

/* Builds the outline of a basic shape or a path (nothing for another element), mapped by the matrix. */
static int
svg_outline_of(
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	struct svg_shape *shape)
{
	struct wb_buffer buffer;
	const char *text;
	float x;
	float y;
	float width;
	float height;
	float rx;
	float ry;
	int error;

	error = 0;
	/* The outline by the kind of element. */
	if (svg_name_is(element, "path")) {
		wb_buffer_init(&buffer);
		text = svg_attribute(element, "d", &buffer);
		if (text != NULL)
			error = svg_shape_path(shape, matrix, text);
		wb_buffer_release(&buffer);
	} else if (svg_name_is(element, "rect")) {
		x = svg_geometry_of(element, style, SVG_GEOMETRY_X, 0.0f);
		y = svg_geometry_of(element, style, SVG_GEOMETRY_Y, 0.0f);
		width = svg_geometry_of(element, style, SVG_GEOMETRY_WIDTH, 0.0f);
		height = svg_geometry_of(element, style, SVG_GEOMETRY_HEIGHT, 0.0f);
		rx = svg_geometry_of(element, style, SVG_GEOMETRY_RX, -1.0f);
		ry = svg_geometry_of(element, style, SVG_GEOMETRY_RY, -1.0f);
		if (rx < 0.0f)
			rx = ry;
		if (ry < 0.0f)
			ry = rx;
		if (rx < 0.0f)
			rx = 0.0f;
		if (ry < 0.0f)
			ry = 0.0f;
		if (width > 0.0f && height > 0.0f)
			error = svg_shape_rect(shape, matrix, x, y, width, height, rx, ry);
	} else if (svg_name_is(element, "circle")) {
		x = svg_geometry_of(element, style, SVG_GEOMETRY_CX, 0.0f);
		y = svg_geometry_of(element, style, SVG_GEOMETRY_CY, 0.0f);
		rx = svg_geometry_of(element, style, SVG_GEOMETRY_R, 0.0f);
		if (rx > 0.0f)
			error = svg_shape_ellipse(shape, matrix, x, y, rx, rx);
	} else if (svg_name_is(element, "ellipse")) {
		x = svg_geometry_of(element, style, SVG_GEOMETRY_CX, 0.0f);
		y = svg_geometry_of(element, style, SVG_GEOMETRY_CY, 0.0f);
		rx = svg_geometry_of(element, style, SVG_GEOMETRY_RX, -1.0f);
		ry = svg_geometry_of(element, style, SVG_GEOMETRY_RY, -1.0f);

		/* A radius that is auto (or missing) is the other one; with neither, nothing is drawn. */
		if (rx < 0.0f)
			rx = ry;
		if (ry < 0.0f)
			ry = rx;
		if (rx > 0.0f && ry > 0.0f)
			error = svg_shape_ellipse(shape, matrix, x, y, rx, ry);
	} else if (svg_name_is(element, "polygon") || svg_name_is(element, "polyline")) {
		wb_buffer_init(&buffer);
		text = svg_attribute(element, "points", &buffer);
		if (text != NULL)
			error = svg_shape_points(shape, matrix, text);
		wb_buffer_release(&buffer);
		if (error == 0 && shape->count > 0 && svg_name_is(element, "polygon"))
			shape->points[0].closed = 1;
	} else if (svg_name_is(element, "line")) {
		x = svg_parse_attribute_number(element, "x1", style->font_size, 0.0f);
		y = svg_parse_attribute_number(element, "y1", style->font_size, 0.0f);
		width = svg_parse_attribute_number(element, "x2", style->font_size, 0.0f);
		height = svg_parse_attribute_number(element, "y2", style->font_size, 0.0f);
		error = svg_shape_point(shape, matrix, x, y, 1);
		if (error == 0)
			error = svg_shape_point(shape, matrix, width, height, 0);
	}
	if (error == 0 && shape->count > 0 && (svg_name_is(element, "rect") || svg_name_is(element, "circle") || svg_name_is(element, "ellipse")))
		shape->points[0].closed = 1;
	return error;
}

/* Resolves an <image> element's rectangle (x, y, width, height) from CSS or attributes and the fetched picture's natural size. */
static int
svg_image_rect(
	const struct svg_run *run,
	const struct dom_element *element,
	const struct svg_style *style,
	float box[4],
	const struct img_bitmap **bitmap_out,
	float natural_out[4])
{
	const struct img_bitmap *bitmap;
	float natural[4];

	/* The rectangle; a negative size stands for auto. */
	box[0] = svg_geometry_of(element, style, SVG_GEOMETRY_X, 0.0f);
	box[1] = svg_geometry_of(element, style, SVG_GEOMETRY_Y, 0.0f);
	box[2] = svg_geometry_of(element, style, SVG_GEOMETRY_WIDTH, -1.0f);
	box[3] = svg_geometry_of(element, style, SVG_GEOMETRY_HEIGHT, -1.0f);

	/* The picture's own size (as a view box from its corner), and the sides that are auto taken from it. */
	bitmap = NULL;
	if (run != NULL && run->page != NULL)
		bitmap = page_svg_image(run->page, element);
	else if (run != NULL && run->embedded != NULL)
		bitmap = svg_embedded_picture(run->embedded, element);
	natural[0] = 0.0f;
	natural[1] = 0.0f;
	natural[2] = 0.0f;
	natural[3] = 0.0f;
	if (bitmap != NULL) {
		natural[2] = (float)(bitmap->has_natural ? bitmap->natural_width : bitmap->width);
		natural[3] = (float)(bitmap->has_natural ? bitmap->natural_height : bitmap->height);
	}
	if (box[2] < 0.0f && box[3] < 0.0f) {
		box[2] = natural[2];
		box[3] = natural[3];
	} else if (box[2] < 0.0f) {
		box[2] = natural[3] > 0.0f ? box[3] * natural[2] / natural[3] : 0.0f;
	} else if (box[3] < 0.0f) {
		box[3] = natural[2] > 0.0f ? box[2] * natural[3] / natural[2] : 0.0f;
	}
	if (bitmap_out != NULL)
		*bitmap_out = bitmap;
	if (natural_out != NULL) {
		natural_out[0] = natural[0];
		natural_out[1] = natural[1];
		natural_out[2] = natural[2];
		natural_out[3] = natural[3];
	}
	if (!(box[2] > 0.0f) || !(box[3] > 0.0f))
		return 0;

	/* Succeeded: the rectangle has positive width and height. */
	return 1;
}

/*
 * Draws an <image>: the picture its href names, as the page fetched it, in
 * the rectangle of x, y, width and height (auto: the picture's size, or its
 * ratio with the other side), placed there by preserveAspectRatio.  A picture
 * of an <img> has no page to fetch with: it draws the ones it holds itself, in
 * data: URLs.
 */
static int
svg_draw_image(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style)
{
	const struct img_bitmap *bitmap;
	struct img_bitmap reduced;
	struct svg_aspect aspect;
	struct svg_source source;
	struct svg_shape shape;
	struct svg_matrix fit;
	float box[4];
	float natural[4];
	float left;
	float top;
	float right;
	float bottom;
	float wide;
	float tall;
	int has_rect;
	int covered;
	int invertible;
	int error;

	/* Hidden, part of a clip path's geometry or of a picture that fetches nothing: not drawn. */
	if (style->invisible ||
	    (canvas->run->page == NULL && canvas->run->embedded == NULL) ||
	    canvas->run->clip_count > canvas->run->mask_count)
		return 0;

	/* Resolves the image's rectangle and its fetched bitmap. */
	has_rect = svg_image_rect(canvas->run, element, style, box, &bitmap, natural);
	if (!has_rect)
		return 0;

	/* A hit test finds the rectangle, whatever has come to be drawn there. */
	memset(&shape, 0, sizeof(shape));
	if (canvas->run->hit_mode) {
		error = svg_shape_rect(&shape, matrix, box[0], box[1], box[2], box[3], 0.0f, 0.0f);
		covered = 0;
		if (error == 0)
			covered = svg_shape_covers(&shape, canvas->run->hit_x, canvas->run->hit_y, SVG_NONZERO);
		if (covered && style->pointer != CSS_POINTER_NONE)
			canvas->run->hit = canvas->run->use_count > 0 ? canvas->run->uses[0] : element;
		free(shape.points);
		return error;
	}
	if (bitmap == NULL ||
	    !(natural[2] > 0.0f) ||
	    !(natural[3] > 0.0f))
		return 0;

	/* Where preserveAspectRatio puts the picture, and the part of it inside the rectangle (slice cuts it). */
	svg_aspect_read(element, &aspect);
	svg_view_box_matrix(natural, box[2], box[3], &aspect, &fit);
	memset(&source, 0, sizeof(source));
	source.bitmap = bitmap;
	source.x = box[0] + fit.e;
	source.y = box[1] + fit.f;
	source.width = natural[2] * fit.a;
	source.height = natural[3] * fit.d;
	left = source.x > box[0] ? source.x : box[0];
	top = source.y > box[1] ? source.y : box[1];
	right = source.x + source.width < box[0] + box[2] ? source.x + source.width : box[0] + box[2];
	bottom = source.y + source.height < box[1] + box[3] ? source.y + source.height : box[1] + box[3];
	invertible = svg_matrix_invert(matrix, &source.inverse);
	if (!(right > left) ||
	    !(bottom > top) ||
	    !invertible)
		return 0;

	/* The nearest texel skips pixels of a picture shown much smaller than it is: averaged down to about its size first. */
	memset(&reduced, 0, sizeof(reduced));
	wide = source.width * sqrtf(matrix->a * matrix->a + matrix->b * matrix->b);
	tall = source.height * sqrtf(matrix->c * matrix->c + matrix->d * matrix->d);
	if ((float)bitmap->width > 2.0f * wide || (float)bitmap->height > 2.0f * tall) {
		error = svg_image_reduce(bitmap, wide, tall, &reduced);
		if (error != 0)
			return error;
		source.bitmap = &reduced;
	}

	/* The rectangle filled with the picture. */
	error = svg_shape_rect(&shape, matrix, left, top, right - left, bottom - top, 0.0f, 0.0f);
	if (error == 0)
		error = svg_fill_source(canvas, &shape, 0xffffffffU, style->opacity, SVG_NONZERO, &source);
	free(shape.points);
	free(reduced.pixels);
	return error;
}

/*
 * Gives the picture an <image> of an svg drawn as an image names by a data:
 * URL, decoded the first time it is asked for (a raster format; an SVG
 * document inside another is not drawn); NULL for any other location and for
 * one that does not decode.
 */
static const struct img_bitmap *
svg_embedded_picture(
	struct svg_embedded *embedded,
	const struct dom_element *element)
{
	struct img_bitmap *bitmap;
	struct net_data data;
	struct net_url url;
	struct wb_buffer buffer;
	const char *text;
	int index;
	int error;

	/* One met before, whether or not it decoded. */
	for (index = 0; index < embedded->count; index++) {
		if (embedded->elements[index] == element)
			return embedded->bitmaps[index].pixels != NULL ? &embedded->bitmaps[index] : NULL;
	}
	if (embedded->count == SVG_EMBEDDED_MAX)
		return NULL;

	/* A place of its own, empty unless it decodes. */
	bitmap = &embedded->bitmaps[embedded->count];
	embedded->elements[embedded->count] = element;
	embedded->count++;

	/* Only a data: URL is read. */
	wb_buffer_init(&buffer);
	text = svg_href(element, &buffer);
	if (text == NULL || strncmp(text, "data:", 5U) != 0) {
		wb_buffer_release(&buffer);
		return NULL;
	}
	error = net_url_parse(text, strlen(text), NULL, &url);
	wb_buffer_release(&buffer);
	if (error != 0)
		return NULL;
	error = net_data_parse(&url, &data);
	net_url_release(&url);
	if (error != 0)
		return NULL;

	/* Its pixels. */
	error = img_decode(data.body.data, data.body.length, bitmap);
	net_data_release(&data);
	if (error != 0) {
		memset(bitmap, 0, sizeof(*bitmap));
		return NULL;
	}

	/* Succeeded: the picture's bitmap. */
	return bitmap->pixels != NULL ? bitmap : NULL;
}

/* Frees the pictures the document held (NULL: none). */
static void
svg_embedded_free(
	struct svg_embedded *embedded)
{
	int index;

	if (embedded == NULL)
		return;
	for (index = 0; index < embedded->count; index++)
		img_bitmap_release(&embedded->bitmaps[index]);
	free(embedded);
}

/*
 * Averages a picture down to about wide by tall pixels (never larger than it
 * is), each the mean of the source pixels it stands for, their colors by
 * their alpha.  Only the pixels and the size of the result are set; the
 * caller frees the pixels.
 */
static int
svg_image_reduce(
	const struct img_bitmap *bitmap,
	float wide,
	float tall,
	struct img_bitmap *reduced)
{
	uint64_t sum[4];
	uint64_t count;
	uint32_t texel;
	uint32_t alpha;
	uint32_t color;
	size_t first;
	size_t last;
	size_t above;
	size_t below;
	size_t column;
	size_t row;
	size_t x;
	size_t y;
	int channel;

	/* The size: at least one pixel, at most the picture's. */
	reduced->width = bitmap->width;
	reduced->height = bitmap->height;
	if (wide < (float)bitmap->width)
		reduced->width = wide > 1.0f ? (int)ceilf(wide) : 1;
	if (tall < (float)bitmap->height)
		reduced->height = tall > 1.0f ? (int)ceilf(tall) : 1;
	reduced->pixels = malloc((size_t)reduced->width * (size_t)reduced->height * sizeof(*reduced->pixels));
	if (reduced->pixels == NULL)
		return ENOMEM;

	/* Each pixel, of the block of the source it covers. */
	for (row = 0; row < (size_t)reduced->height; row++) {
		above = row * (size_t)bitmap->height / (size_t)reduced->height;
		below = (row + 1U) * (size_t)bitmap->height / (size_t)reduced->height;
		for (column = 0; column < (size_t)reduced->width; column++) {
			first = column * (size_t)bitmap->width / (size_t)reduced->width;
			last = (column + 1U) * (size_t)bitmap->width / (size_t)reduced->width;

			/* The sums of the alpha, and of each color by the alpha. */
			memset(sum, 0, sizeof(sum));
			for (y = above; y < below; y++) {
				for (x = first; x < last; x++) {
					texel = bitmap->pixels[y * (size_t)bitmap->width + x];
					alpha = texel >> 24;
					sum[0] += alpha;
					for (channel = 1; channel < 4; channel++)
						sum[channel] += ((texel >> (24 - 8 * channel)) & 0xffU) * alpha;
				}
			}

			/* Their means, the colors straight again. */
			count = (uint64_t)(below - above) * (uint64_t)(last - first);
			texel = (uint32_t)((sum[0] + count / 2U) / count) << 24;
			for (channel = 1; channel < 4; channel++) {
				color = 0;
				if (sum[0] != 0)
					color = (uint32_t)((sum[channel] + sum[0] / 2U) / sum[0]);
				texel |= color << (24 - 8 * channel);
			}
			reduced->pixels[row * (size_t)reduced->width + column] = texel;
		}
	}

	/* Succeeded: the smaller picture. */
	return 0;
}

/* Draws one shape element. */
static int
svg_draw_element(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style)
{
	struct svg_shape shape;
	int error;

	/* A shape with neither a fill, a stroke nor markers draws nothing. */
	if (style->fill_none && style->stroke_none && !svg_has_markers(element, style) &&
	    (!canvas->run->hit_mode || style->pointer <= CSS_POINTER_VISIBLE_PAINTED))
		return 0;
	memset(&shape, 0, sizeof(shape));

	/* The outline by the kind of element. */
	error = svg_outline_of(element, matrix, style, &shape);
	if (error != 0) {
		free(shape.points);
		return error;
	}
	if (shape.count < 2U) {
		free(shape.points);
		return 0;
	}

	/* Painted. */
	error = svg_paint_shape(canvas, element, &shape, matrix, style);
	free(shape.points);
	return error;
}

/*
 * Makes the paints of a style the ones its pointer-events lets a hit test
 * find: a fill or a stroke it names counts even when none is painted, and
 * one it leaves out does not.
 */
static void
svg_pointer_paints(
	struct svg_style *style)
{
	int filled;
	int stroked;

	/* What is painted counts for the other values. */
	switch (style->pointer) {
	case CSS_POINTER_VISIBLE_FILL:
	case CSS_POINTER_FILL:
		filled = 1;
		stroked = 0;
		break;
	case CSS_POINTER_VISIBLE_STROKE:
	case CSS_POINTER_STROKE:
		filled = 0;
		stroked = 1;
		break;
	case CSS_POINTER_VISIBLE:
	case CSS_POINTER_ALL:
	case CSS_POINTER_BOUNDING_BOX:
		filled = 1;
		stroked = 1;
		break;
	default:
		return;
	}

	/* A plain paint stands for each one, whatever paints it. */
	style->fill_ref[0] = '\0';
	style->stroke_ref[0] = '\0';
	style->fill_none = !filled;
	style->stroke_none = !stroked;
}

/* Fills and then strokes a shape's outline with an element's paints; a hit test notes the element when the outline covers its point. */
static int
svg_paint_shape(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	const struct svg_style *style)
{
	const struct dom_element *root;
	const struct dom_node *top;
	const struct svg_source *use;
	enum svg_server server;
	enum svg_rule rule;
	uint32_t color;
	uint32_t solid;
	float alpha;
	float bbox[4];
	float scale;
	float reach;
	int touched;
	int error;
	struct svg_style hit_style;
	struct svg_gradient gradient;
	struct svg_tile tile;
	struct svg_source source;

	/* A hidden element paints nothing, and so is not hit. */
	if (style->invisible)
		return 0;

	/* What opts out of the pointer is not hit either (it still gives a clip path its shape, and has a place). */
	touched = canvas->run->hit_mode && canvas->run->find == NULL && canvas->run->clip_count <= canvas->run->mask_count;
	if (touched && style->pointer == CSS_POINTER_NONE)
		return 0;

	/* A hit test finds a paint that is not none however faint it is drawn: the opacities do not count. */
	if (canvas->run->hit_mode) {
		hit_style = *style;
		hit_style.fill_opacity = 1.0f;
		hit_style.stroke_opacity = 1.0f;
		hit_style.opacity = 1.0f;
		if (touched)
			svg_pointer_paints(&hit_style);
		style = &hit_style;
	}
	error = 0;
	color = style->fill_current ? style->color : style->fill;
	alpha = style->fill_opacity * style->opacity;
	use = NULL;
	root = NULL;
	memset(&source, 0, sizeof(source));
	memset(&tile, 0, sizeof(tile));
	if (style->fill_ref[0] != '\0' || style->stroke_ref[0] != '\0') {
		top = &element->node;
		while (top->parent != NULL && top->parent->type == DOM_ELEMENT)
			top = top->parent;
		root = (const struct dom_element *)top;
		svg_shape_user_bbox(shape, matrix, bbox);
	}

	/* A paint server's fill: a gradient or a pattern is looked up per pixel; a reference that leads nowhere paints its fallback, or nothing. */
	if (style->fill_ref[0] != '\0' && alpha > 0.0f && !style->fill_none && shape->count >= 3U) {
		error = svg_paint_server(canvas, root, style->fill_ref, style->color, bbox, matrix, shape, 0.0f, &gradient, &tile, &source, &solid, &server);
		if (error != 0)
			return error;
		if (server == SVG_SERVER_NONE || (server == SVG_SERVER_INVALID && !style->fill_fallback))
			alpha = 0.0f;
		else if (server == SVG_SERVER_SOLID)
			color = solid;
		else if (server == SVG_SERVER_GRADIENT || server == SVG_SERVER_PATTERN) {
			color = 0xffffffffU;
			use = &source;
		}
	}

	/* A clipPath fills its geometry using clip-rule rather than fill-rule. */
	rule = style->rule;
	if (canvas->run->clip_count > canvas->run->mask_count)
		rule = style->clip_rule;

	/* Filled. */
	canvas->run->hit_covered = 0;
	if (alpha > 0.0f && !style->fill_none && shape->count >= 3U)
		error = svg_fill_source(canvas, shape, color, alpha, rule, use);

	/* The fill's tile is done with. */
	svg_tile_release(&tile);

	/* Then stroked, over the fill. */
	if (error == 0 && !style->stroke_none && style->stroke_width > 0.0f) {
		color = style->stroke_current ? style->color : style->stroke;
		alpha = style->stroke_opacity * style->opacity;
		use = NULL;
		if (style->stroke_ref[0] != '\0' && alpha > 0.0f) {
			/* How far the stroke reaches past the points, in device pixels: its width and its miter corners, and a pixel. */
			scale = sqrtf(fabsf(matrix->a * matrix->d - matrix->b * matrix->c));
			reach = style->stroke_miterlimit > 1.0f ? style->stroke_miterlimit : 1.0f;
			error = svg_paint_server(canvas, root, style->stroke_ref, style->color, bbox, matrix, shape, style->stroke_width * scale * reach + 1.0f,
			    &gradient, &tile, &source, &solid, &server);
			if (error != 0)
				return error;
			if (server == SVG_SERVER_NONE || (server == SVG_SERVER_INVALID && !style->stroke_fallback))
				alpha = 0.0f;
			else if (server == SVG_SERVER_SOLID)
				color = solid;
			else if (server == SVG_SERVER_GRADIENT || server == SVG_SERVER_PATTERN) {
				color = 0xffffffffU;
				use = &source;
			}
		}
		if (alpha > 0.0f)
			error = svg_stroke(canvas, element, shape, matrix, style, color, alpha, use);
		svg_tile_release(&tile);
	}

	if (error == 0 && !canvas->run->hit_mode && canvas->run->clip_count <= canvas->run->mask_count &&
	    svg_has_markers(element, style))
		error = svg_paint_markers(canvas, element, matrix, style);

	/* A hit test notes the shape that covers its point, or the outermost <use> it is drawn for. */
	if (canvas->run->hit_covered)
		canvas->run->hit = canvas->run->use_count > 0 ? canvas->run->uses[0] : element;
	return error;
}

/* The scratch the glyphs' outlines are read into, grown to the largest glyph's. */
struct svg_glyphs {
	struct truetype_outline_point *points;
	unsigned point_capacity;
	unsigned *ends;
	unsigned contour_capacity;
};

/* The lists an element of a text gives its characters. */
enum { SVG_TEXT_X, SVG_TEXT_Y, SVG_TEXT_DX, SVG_TEXT_DY, SVG_TEXT_ROTATE, SVG_TEXT_LISTS };

/* An element's lists: the values of each, the number of its first character in the text, and the element around it. */
struct svg_text_lists {
	struct wb_vector values[SVG_TEXT_LISTS];
	size_t first;
	const struct svg_text_lists *outer;
};

/* One chunk of a text (the characters from one given an x or y to the next): where it starts, how wide it is, and how it is anchored. */
struct svg_text_chunk {
	float start;
	float width;
	int anchor;
};

/*
 * A <text> being laid out: the pen in its user space, a collapsed space
 * waiting for the next character, the lists of the elements it is in, the
 * number of the next character, its turn in degrees, the chunks and how many
 * have started, and whether only the pen moves.  matrix places the character
 * being drawn (turned about its origin); base is the text's own, which its
 * paints are measured in.
 */
struct svg_text {
	struct svg_canvas *canvas;
	struct svg_run *run;
	const struct svg_matrix *matrix;
	const struct svg_matrix *base;
	struct svg_glyphs glyphs;
	float x;
	float y;
	float shift;
	float drop;
	int started;
	int space;
	int preserve;
	int measure;
	int box_mode;
	float box_bounds[4];
	int box_has;
	struct wb_vector chunks;
	size_t chunk;
	const struct svg_text_lists *lists;
	size_t index;
	float turn;
	/* Where a box records its characters, or NULL; spill is set when a space held on leaving the element asked for is its. */
	struct bind_svg_chars *chars;
	int spill;
	/*
	 * For a search of the place nearest a point (svg_run's near): the text node being laid out, where each of its units
	 * as they are drawn comes from (NULL: the node is not looked at), and where the space held comes from.
	 */
	const struct dom_node *node;
	struct svg_text_source *sources;
	struct svg_text_source held;
};

/*
 * Reads one length of a text's list at the cursor and moves past it: a number
 * with a unit as svg_length takes, or a percentage of the viewport's width
 * (x, dx) or height (y, dy), and then white space, a comma or the end.
 */
static int
svg_text_length(
	const char **cursor,
	const char *name,
	float font_size,
	float *value)
{
	float number;
	float size;

	if (!svg_number(cursor, &number))
		return 0;
	if (**cursor == '%') {
		(*cursor)++;
		size = (name[strlen(name) - 1] == 'y' ? svg_view_height : svg_view_width) / 100.0f;
	} else if (!svg_unit_size(cursor, font_size, &size))
		return 0;
	/* The end of the string is in the set too. */
	if (strchr(" \t\n\f\r,", **cursor) == NULL)
		return 0;
	*value = number * size;
	return 1;
}

/*
 * Reads every value of an attribute's list (x, y, dx, dy, or rotate, which
 * takes numbers alone) into values, floats; a list with a value that cannot
 * be read is left empty, as no list.  Returns 0 or ENOMEM.
 */
static int
svg_text_list_read(
	const struct dom_element *element,
	const char *name,
	int rotate,
	float font_size,
	struct wb_vector *values)
{
	struct wb_buffer buffer;
	const char *text;
	const char *after;
	float value;
	int good;
	int error;

	/* No attribute, no values. */
	error = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(element, name, &buffer);

	/* One value after the other, each followed by white space, a comma or the end. */
	while (text != NULL) {
		if (rotate) {
			good = svg_number(&text, &value);
			if (good) {
				after = strchr(" \t\n\f\r,", *text);
				if (after == NULL)
					good = 0;
			}
		} else {
			good = svg_text_length(&text, name, font_size, &value);
		}
		if (!good) {
			wb_vector_clear(values);
			break;
		}
		error = wb_vector_push(values, &value);
		if (error != 0)
			break;
		svg_skip(&text);
		if (*text == '\0')
			break;
	}
	wb_buffer_release(&buffer);
	return error;
}

/*
 * Makes an element's lists the innermost ones of a text, its first character
 * being the next one (after a space still held, which is the outer
 * element's).  svg_text_lists_leave takes them out again, after a failure
 * too.  Returns 0 or ENOMEM.
 */
static int
svg_text_lists_enter(
	struct svg_text *text,
	const struct dom_element *element,
	float font_size,
	struct svg_text_lists *lists)
{
	static const char *const names[SVG_TEXT_LISTS] = { "x", "y", "dx", "dy", "rotate" };
	int which;
	int error;

	/* The lists, inside the ones of the element around. */
	for (which = 0; which < SVG_TEXT_LISTS; which++)
		wb_vector_init(&lists->values[which], sizeof(float));
	lists->first = text->index;
	if (text->space)
		lists->first++;
	lists->outer = text->lists;
	text->lists = lists;

	/* Their values. */
	for (which = 0; which < SVG_TEXT_LISTS; which++) {
		error = svg_text_list_read(element, names[which], which == SVG_TEXT_ROTATE, font_size, &lists->values[which]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the lists are the innermost ones. */
	return 0;
}

/* Takes an element's lists out of a text again. */
static void
svg_text_lists_leave(
	struct svg_text *text,
	struct svg_text_lists *lists)
{
	int which;

	/* The outer element's lists are the innermost ones again. */
	text->lists = lists->outer;
	for (which = 0; which < SVG_TEXT_LISTS; which++)
		wb_vector_release(&lists->values[which]);
}

/*
 * Finds the value a list gives the next character: the innermost element's
 * that reaches it, numbered from that element's first character; the last
 * angle of a rotate goes on for the characters after it.  Returns 0 when no
 * list has one.
 */
static int
svg_text_list_find(
	const struct svg_text *text,
	int which,
	float *value)
{
	const struct svg_text_lists *lists;
	const float *found;
	size_t count;
	size_t at;

	/* From the innermost element outward. */
	for (lists = text->lists; lists != NULL; lists = lists->outer) {
		if (text->index < lists->first)
			continue;
		at = text->index - lists->first;
		count = lists->values[which].count;
		if (which == SVG_TEXT_ROTATE && count != 0U && at >= count)
			at = count - 1U;
		if (at < count) {
			found = wb_vector_at(&lists->values[which], at);
			*value = *found;
			return 1;
		}
	}

	/* No list has a value for it. */
	return 0;
}

/*
 * Puts the pen where the lists place the next character, and reads its turn: a
 * character given an x or a y, and the first one, start a chunk.  Returns 0 or
 * ENOMEM.
 */
static int
svg_text_step(
	struct svg_text *text,
	const struct svg_style *style)
{
	float value;
	float x;
	int absolute_x;
	int absolute_y;
	int found;
	int error;

	/* An absolute x and y, then the moves. */
	x = text->x;
	absolute_x = svg_text_list_find(text, SVG_TEXT_X, &value);
	if (absolute_x)
		x = value;
	absolute_y = svg_text_list_find(text, SVG_TEXT_Y, &value);
	if (absolute_y)
		text->y = value;
	found = svg_text_list_find(text, SVG_TEXT_DX, &value);
	if (found)
		x += value;
	found = svg_text_list_find(text, SVG_TEXT_DY, &value);
	if (found)
		text->y += value;

	/* A new chunk, measured up to the pen before it moves. */
	if (absolute_x || absolute_y || text->chunk == 0U) {
		error = svg_text_chunk_begin(text, style->anchor, x);
		if (error != 0)
			return error;
	}
	text->x = x;

	/* The character's turn. */
	text->turn = 0.0f;
	found = svg_text_list_find(text, SVG_TEXT_ROTATE, &value);
	if (found)
		text->turn = value;

	/* Succeeded: the pen is at the character. */
	return 0;
}

/*
 * Starts a chunk of a text at x: the measuring pass closes the chunk before it
 * at the pen (its width is what the anchor shifts by) and adds this one; the
 * drawing pass takes this chunk's shift, none when nothing was measured.
 * Returns 0 or ENOMEM.
 */
static int
svg_text_chunk_begin(
	struct svg_text *text,
	int anchor,
	float x)
{
	struct svg_text_chunk *measured;
	struct svg_text_chunk chunk;
	int error;

	/* The measuring pass records the chunk; the drawing pass takes its shift. */
	if (text->measure) {
		/* The chunk before ends at the pen. */
		if (text->chunk > 0U) {
			measured = wb_vector_at(&text->chunks, text->chunk - 1U);
			measured->width = text->x - measured->start;
		}
		chunk.start = x;
		chunk.width = 0.0f;
		chunk.anchor = anchor;
		error = wb_vector_push(&text->chunks, &chunk);
		if (error != 0)
			return error;
	} else {
		/* Its anchor moves it back by half or the whole of its width. */
		text->shift = 0.0f;
		if (text->chunk < text->chunks.count) {
			measured = wb_vector_at(&text->chunks, text->chunk);
			if (measured->anchor == 1)
				text->shift = -measured->width * 0.5f;
			else if (measured->anchor == 2)
				text->shift = -measured->width;
		}
	}
	text->chunk++;

	/* Succeeded: the chunk has started. */
	return 0;
}

/* Reads a glyph's outline into the scratch, growing it when the glyph needs more.  Returns 0, ENOMEM, or an error for a glyph without an outline. */
static int
svg_glyph_read(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	struct svg_glyphs *glyphs,
	struct truetype_glyph_outline *outline,
	unsigned *units_per_em)
{
	struct truetype_outline_point *points;
	unsigned *ends;
	int face;
	int error;

	for (;;) {
		memset(outline, 0, sizeof(*outline));
		outline->points = glyphs->points;
		outline->point_capacity = glyphs->point_capacity;
		outline->contour_ends = glyphs->ends;
		outline->contour_capacity = glyphs->contour_capacity;
		error = text_glyph_outline(system, font, code_point, outline, units_per_em, &face);
		if (error != ENOSPC)
			return error;
		if (outline->point_count <= glyphs->point_capacity && outline->contour_count <= glyphs->contour_capacity)
			return EINVAL;
		if (outline->point_count > glyphs->point_capacity) {
			points = realloc(glyphs->points, (size_t)outline->point_count * sizeof(*points));
			if (points == NULL)
				return ENOMEM;
			glyphs->points = points;
			glyphs->point_capacity = outline->point_count;
		}
		if (outline->contour_count > glyphs->contour_capacity) {
			ends = realloc(glyphs->ends, (size_t)outline->contour_count * sizeof(*ends));
			if (ends == NULL)
				return ENOMEM;
			glyphs->ends = ends;
			glyphs->contour_capacity = outline->contour_count;
		}
	}
}

/* Adds a glyph's quadratic curve (design units, y up) from a point through a control point to another, cut into lines. */
static int
svg_glyph_quad(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	const struct truetype_outline_point *from,
	const struct truetype_outline_point *control,
	const struct truetype_outline_point *to,
	const float place[3])
{
	float t;
	float u;
	int step;
	int error;

	error = 0;
	for (step = 1; step <= SVG_GLYPH_STEPS && error == 0; step++) {
		t = (float)step / (float)SVG_GLYPH_STEPS;
		u = 1.0f - t;
		error = svg_shape_point(shape, matrix,
		    place[0] + (u * u * from->x + 2.0f * u * t * control->x + t * t * to->x) * place[2],
		    place[1] - (u * u * from->y + 2.0f * u * t * control->y + t * t * to->y) * place[2],
		    step < SVG_GLYPH_STEPS ? SVG_POINT_SMOOTH : 0);
	}
	return error;
}

/*
 * Adds one contour of a glyph's outline (design units, y up) to a shape as a
 * closed subpath, the design units placed by place (the pen's x and y and the
 * scale): quadratic curves through the points, an off-curve point after an
 * off-curve one implying the on-curve point between them, as the glyf table
 * stores them.
 */
static int
svg_glyph_contour(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	const struct truetype_outline_point *points,
	unsigned count,
	const float place[3])
{
	struct truetype_outline_point origin;
	struct truetype_outline_point from;
	struct truetype_outline_point control;
	struct truetype_outline_point middle;
	size_t begin;
	unsigned first;
	unsigned last;
	unsigned index;
	int pending;
	int error;

	/* A contour of one point has no shape. */
	if (count < 2U)
		return 0;

	/* The start: the first point when it is on the curve, else the last, else the middle of the two. */
	first = 0U;
	last = count;
	if (points[0].on_curve) {
		origin = points[0];
		first = 1U;
	} else if (points[count - 1U].on_curve) {
		origin = points[count - 1U];
		last = count - 1U;
	} else {
		origin.x = (points[0].x + points[count - 1U].x) / 2.0f;
		origin.y = (points[0].y + points[count - 1U].y) / 2.0f;
		origin.on_curve = 1U;
	}
	begin = shape->count;
	error = svg_shape_point(shape, matrix, place[0] + origin.x * place[2], place[1] - origin.y * place[2], 1);

	/* The rest of the points. */
	from = origin;
	control = origin;
	pending = 0;
	for (index = first; index < last && error == 0; index++) {
		if (points[index].on_curve) {
			if (pending)
				error = svg_glyph_quad(shape, matrix, &from, &control, &points[index], place);
			else
				error = svg_shape_point(shape, matrix, place[0] + points[index].x * place[2], place[1] - points[index].y * place[2], 0);
			from = points[index];
			pending = 0;
		} else if (pending) {
			middle.x = (control.x + points[index].x) / 2.0f;
			middle.y = (control.y + points[index].y) / 2.0f;
			middle.on_curve = 1U;
			error = svg_glyph_quad(shape, matrix, &from, &control, &middle, place);
			from = middle;
			control = points[index];
		} else {
			control = points[index];
			pending = 1;
		}
	}

	/* A curve still open ends at the start; the subpath is closed. */
	if (error == 0 && pending)
		error = svg_glyph_quad(shape, matrix, &from, &control, &origin, place);
	if (error == 0 && begin < shape->count)
		shape->points[begin].closed = 1;
	return error;
}

/*
 * Draws one color bitmap glyph (such as a color emoji) at the current pen:
 * any outline contours accumulated before it are painted first to preserve
 * glyph draw order, then the glyph's premultiplied bitmap is unpremultiplied
 * into a temporary image and composited through the active SVG transform.
 */
static int
svg_text_color_glyph(
	struct svg_text *text,
	const struct dom_element *element,
	const struct svg_style *style,
	struct svg_shape *shape,
	const struct text_font *font,
	float size,
	uint32_t code_point)
{
	struct svg_style filled;
	struct svg_shape quad;
	struct svg_source source;
	struct img_bitmap picture;
	struct img_bitmap reduced;
	struct text_glyph glyph;
	struct text_font inked;
	struct text_system *system;
	const uint32_t *words;
	uint32_t word;
	uint32_t straight;
	uint32_t alpha_byte;
	uint32_t channel;
	uint32_t paint_color;
	uint32_t ink;
	unsigned shift;
	size_t count;
	size_t index;
	float color_alpha;
	float alpha;
	float scale;
	float rect_x;
	float rect_y;
	float rect_w;
	float rect_h;
	float wide;
	float tall;
	int invertible;
	int error;

	/* Hidden text draws nothing. */
	if (style->invisible)
		return 0;

	/* Resolves the effective alpha from fill, or from stroke when fill is none (a reference leaves the layers black). */
	ink = 0xff000000U;
	if (!style->fill_none) {
		if (style->fill_ref[0] != '\0') {
			color_alpha = 1.0f;
		} else {
			paint_color = style->fill_current ? style->color : style->fill;
			color_alpha = (float)((paint_color >> 24) & 0xffU) / 255.0f;
			ink |= paint_color & 0xffffffU;
		}
		alpha = style->opacity * style->fill_opacity * color_alpha;
	} else if (!style->stroke_none) {
		if (style->stroke_ref[0] != '\0') {
			color_alpha = 1.0f;
		} else {
			paint_color = style->stroke_current ? style->color : style->stroke;
			color_alpha = (float)((paint_color >> 24) & 0xffU) / 255.0f;
			ink |= paint_color & 0xffffffU;
		}
		alpha = style->opacity * style->stroke_opacity * color_alpha;
	} else {
		/* Neither fill nor stroke is active. */
		return 0;
	}

	/* Transparent paint draws nothing. */
	if (!(alpha > 0.0f))
		return 0;

	/* Paints any earlier outline glyphs first so this glyph composites over them. */
	if (shape->count >= 2U) {
		filled = *style;
		filled.rule = SVG_NONZERO;
		error = svg_paint_shape(text->canvas, element, shape, text->base, &filled);
		shape->count = 0U;
		if (error != 0)
			return error;
	}

	/* Fetches the color bitmap from the text cache (stays live until font_cache_clear). */
	system = text->run->text;
	inked = *font;
	inked.ink = ink;
	error = text_glyph(system, &inked, code_point, 1, &glyph);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : 0;
	if (!glyph.colored || glyph.bitmap == NULL || glyph.width <= 0 || glyph.height <= 0)
		return 0;

	/* Unpremultiplies the cached ARGB words into straight-alpha pixels for svg_composite_row. */
	memset(&picture, 0, sizeof(picture));
	error = img_bitmap_create(&picture, glyph.width, glyph.height);
	if (error != 0)
		return error;
	words = (const uint32_t *)(const void *)glyph.bitmap;
	count = (size_t)glyph.width * (size_t)glyph.height;
	for (index = 0; index < count; index++) {
		word = words[index];
		alpha_byte = word >> 24;
		straight = 0U;
		if (alpha_byte == 255U) {
			straight = word;
		} else if (alpha_byte != 0U) {
			straight = alpha_byte << 24;
			for (shift = 0U; shift < 24U; shift += 8U) {
				channel = (word >> shift) & 0xffU;
				channel = (channel * 255U + alpha_byte / 2U) / alpha_byte;
				if (channel > 255U)
					channel = 255U;
				straight |= channel << shift;
			}
		}
		picture.pixels[index] = straight;
	}

	/* Places the glyph quad in user space and inverts the active SVG transform. */
	scale = size / font->size;
	rect_x = text->x + text->shift + (float)glyph.left * scale;
	rect_y = text->y + text->drop - (float)glyph.top * scale;
	rect_w = (float)glyph.width * scale;
	rect_h = (float)glyph.height * scale;
	memset(&source, 0, sizeof(source));
	source.bitmap = &picture;
	source.x = rect_x;
	source.y = rect_y;
	source.width = rect_w;
	source.height = rect_h;
	invertible = svg_matrix_invert(text->matrix, &source.inverse);
	if (!invertible) {
		img_bitmap_release(&picture);
		return 0;
	}

	/* Averages the bitmap down when heavily minified so texels are not skipped. */
	memset(&reduced, 0, sizeof(reduced));
	wide = rect_w * sqrtf(text->matrix->a * text->matrix->a + text->matrix->b * text->matrix->b);
	tall = rect_h * sqrtf(text->matrix->c * text->matrix->c + text->matrix->d * text->matrix->d);
	if ((float)picture.width > 2.0f * wide || (float)picture.height > 2.0f * tall) {
		error = svg_image_reduce(&picture, wide, tall, &reduced);
		if (error != 0) {
			img_bitmap_release(&picture);
			return error;
		}
		source.bitmap = &reduced;
	}

	/* Builds the transformed quad and composites the color bitmap onto the canvas. */
	memset(&quad, 0, sizeof(quad));
	error = svg_shape_rect(&quad, text->matrix, rect_x, rect_y, rect_w, rect_h, 0.0f, 0.0f);
	if (error == 0)
		error = svg_fill_source(text->canvas, &quad, 0xffffffffU, alpha, SVG_NONZERO, &source);
	free(quad.points);
	free(reduced.pixels);
	img_bitmap_release(&picture);

	/* Propagates allocation failure or vector-recorder fallback. */
	return error;
}

/*
 * Places one character at the pen, turned about its origin when the lists turn
 * it, and moves the pen by its advance, which a turn leaves as it is.
 */
static int
svg_text_glyph(
	struct svg_text *text,
	const struct dom_element *element,
	const struct svg_style *style,
	struct svg_shape *shape,
	const struct text_font *font,
	const struct text_metrics *vertical,
	float size,
	struct text_shape_walk *walk,
	const struct text_shaped *shaped)
{
	struct text_glyph glyph;
	struct svg_matrix around;
	struct svg_matrix turned;
	const struct svg_matrix *turn;
	float advance;
	float scale;
	float pen;
	int error;

	/* The advance, at the font's size scaled to the text's, with the kerning of the character after it. */
	error = text_shaped_glyph(walk, shaped, &glyph);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : 0;
	advance = (float)glyph.advance_units / 64.0f * size / font->size;
	if (text->measure) {
		text->x += advance;
		return 0;
	}

	/* A box that records its characters keeps this one where the pen is. */
	scale = size / font->size;
	if (text->chars != NULL) {
		error = svg_text_record(text, shaped->units, advance, (float)vertical->ascent * scale, (float)vertical->descent * scale);
		if (error != 0)
			return error;
	}

	/* A turned character is placed through the turn, then the text's matrix (a box has none). */
	turn = NULL;
	if (text->turn != 0.0f) {
		svg_text_turn(text, &around);
		turn = &around;
		if (text->base != NULL) {
			svg_matrix_multiply(&turned, text->base, &around);
			text->matrix = &turned;
		}
	}

	/* A search for the place nearest a point looks at the character's cell. */
	if (text->sources != NULL && shaped->units > 0U)
		svg_text_near_glyph(text, shaped, advance, (float)vertical->ascent * scale, (float)vertical->descent * scale);
	pen = text->x;
	text->x += (float)glyph.place_units / 64.0f * size / font->size;
	error = svg_text_glyph_place(text, element, style, shape, font, vertical, size, shaped->code_point, &glyph, advance, turn);
	text->matrix = text->base;
	text->x = pen + advance;
	return error;
}

/*
 * Records a character for script: units entries (its UTF-16 units) of the
 * same place, the first of them the lead.  A glyph of no units, left over
 * from the characters before it, widens the last of them.  Returns 0 or
 * ENOMEM.
 */
static int
svg_text_record(
	struct svg_text *text,
	size_t units,
	float advance,
	float ascent,
	float descent)
{
	struct bind_svg_chars *chars;
	struct bind_svg_char *items;
	struct bind_svg_char entry;
	size_t capacity;
	size_t index;

	/* A glyph of no characters moves the pen further over the one before. */
	chars = text->chars;
	if (units == 0U) {
		for (index = chars->count; index > 0U; index--) {
			chars->items[index - 1U].advance += advance;
			if (chars->items[index - 1U].lead)
				break;
		}
		return 0;
	}

	/* The array grows to hold them, twice as large each time. */
	while (units > chars->capacity - chars->count) {
		capacity = chars->capacity * 2U;
		if (capacity == 0U)
			capacity = 64U;
		if (capacity > SIZE_MAX / sizeof(*items))
			return ENOMEM;
		items = realloc(chars->items, capacity * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		chars->items = items;
		chars->capacity = capacity;
	}

	/* One entry for each unit, at the pen before it moves. */
	entry.x = text->x + text->shift;
	entry.y = text->y;
	entry.advance = advance;
	entry.ascent = ascent;
	entry.descent = descent;
	entry.drop = text->drop;
	entry.turn = text->turn;
	entry.lead = 1;
	for (index = 0; index < units; index++) {
		chars->items[chars->count++] = entry;
		entry.lead = 0;
	}

	/* Succeeded: the character is recorded. */
	return 0;
}

/*
 * Keeps the boundary beside a character when its cell, at the pen, is nearer
 * the point of the search than those before it: the one before it, or the one
 * after it when the point is on the later half of the cell.
 */
static void
svg_text_near_glyph(
	const struct svg_text *text,
	const struct text_shaped *shaped,
	float advance,
	float ascent,
	float descent)
{
	struct svg_text_near *near;
	struct svg_matrix inverse;
	const struct svg_run *run;
	const struct svg_matrix *matrix;
	float left;
	float top;
	float bottom;
	float x;
	float y;
	float cell_x;
	float cell_y;
	float across;
	float down;
	float distance;
	int invertible;

	/* The point as the character is laid out, its turn and the text's matrix taken back. */
	run = text->run;
	near = run->near;
	matrix = text->matrix;
	invertible = svg_matrix_invert(matrix, &inverse);
	if (!invertible)
		return;
	x = inverse.a * run->hit_x + inverse.c * run->hit_y + inverse.e;
	y = inverse.b * run->hit_x + inverse.d * run->hit_y + inverse.f;

	/* The place of the cell nearest it. */
	left = text->x + text->shift;
	top = text->y + text->drop - ascent;
	bottom = text->y + text->drop + descent;
	cell_x = fminf(fmaxf(x, left), left + advance);
	cell_y = fminf(fmaxf(y, top), bottom);

	/* How far that is in the picture, where the texts of other matrices are measured too. */
	across = matrix->a * (x - cell_x) + matrix->c * (y - cell_y);
	down = matrix->b * (x - cell_x) + matrix->d * (y - cell_y);
	distance = across * across + down * down;
	if (near->found && !(distance < near->distance))
		return;

	/* The boundary before the character, or after the last unit it is drawn for. */
	near->found = 1;
	near->distance = distance;
	near->place = text->sources[shaped->offset];
	if (x >= left + advance / 2.0f) {
		near->place = text->sources[shaped->offset + shaped->units - 1U];
		near->place.offset++;
	}
}

/* Gives the turn of the next character: about its origin on the baseline, before the baseline is moved. */
static void
svg_text_turn(
	const struct svg_text *text,
	struct svg_matrix *around)
{
	float radians;
	float cosine;
	float sine;
	float x;
	float y;

	/* Moves the origin to zero, turns, and moves it back. */
	x = text->x + text->shift;
	y = text->y;
	radians = text->turn * 3.14159265f / 180.0f;
	cosine = cosf(radians);
	sine = sinf(radians);
	around->a = cosine;
	around->b = sine;
	around->c = -sine;
	around->d = cosine;
	around->e = x - cosine * x + sine * y;
	around->f = y - sine * x - cosine * y;
}

/*
 * Puts one character's mark at the pen: its cell in the box, for a box (around
 * turns it, NULL for none); else its outline or its picture into the drawing
 * through text->matrix, or for a hit test its cell (the advance across, the
 * font's ascent and descent up and down), which is what a point on text hits.
 */
static int
svg_text_glyph_place(
	struct svg_text *text,
	const struct dom_element *element,
	const struct svg_style *style,
	struct svg_shape *shape,
	const struct text_font *font,
	const struct text_metrics *vertical,
	float size,
	uint32_t code_point,
	const struct text_glyph *glyph,
	float advance,
	const struct svg_matrix *around)
{
	struct truetype_glyph_outline outline;
	struct text_system *system;
	size_t begin;
	unsigned units_per_em;
	unsigned contour;
	unsigned from;
	float place[3];
	float rect[4];
	float ascent;
	float descent;
	float scale;
	float left;
	float right;
	float top;
	float bottom;
	float ink_left;
	float ink_right;
	float ink_top;
	float ink_bottom;
	int hidden;
	int error;

	/* The fonts, for the glyph's picture or outline. */
	system = text->run->text;

	/* Bounding box collection: unions each character's cell and ink overhang in user space. */
	if (text->box_mode) {
		scale = size / font->size;
		ascent = (float)vertical->ascent * scale;
		descent = (float)vertical->descent * scale;
		left = 0.0f;
		right = advance;
		top = -ascent;
		bottom = descent;
		if (glyph->width > 0 && glyph->height > 0) {
			/* Coverage bitmaps carry one extra stride column; color bitmaps use exact pixel width. */
			ink_left = (float)glyph->left * scale;
			ink_right = (float)(glyph->left + glyph->width - (glyph->colored ? 0 : 1)) * scale;
			ink_top = -(float)glyph->top * scale;
			ink_bottom = (float)(glyph->height - glyph->top) * scale;
			if (ink_left < left)
				left = ink_left;
			if (ink_right > right)
				right = ink_right;
			if (ink_top < top)
				top = ink_top;
			if (ink_bottom > bottom)
				bottom = ink_bottom;
		}
		rect[0] = text->x + text->shift + left;
		rect[1] = text->y + text->drop + top;
		rect[2] = right - left;
		rect[3] = bottom - top;
		svg_bounds_transform(text->box_bounds, &text->box_has, rect, around);
		return 0;
	}

	/* A hit test's cell. */
	if (text->run->hit_mode) {
		ascent = (float)vertical->ascent * size / font->size;
		descent = (float)vertical->descent * size / font->size;
		begin = shape->count;
		error = svg_shape_rect(shape, text->matrix, text->x + text->shift, text->y + text->drop - ascent, advance, ascent + descent, 0.0f, 0.0f);
		if (error == 0 && begin < shape->count)
			shape->points[begin].closed = 1;
		return error;
	}

	/* A character whose web font is loading in its block period takes its place without showing. */
	hidden = 0;
	if (glyph->waiting != 0)
		hidden = text_glyph_hidden(system, glyph);
	if (hidden)
		return 0;

	/* Color bitmap glyphs (such as color emoji) composite as bitmaps instead of vector outlines. */
	if (glyph->colored) {
		error = svg_text_color_glyph(text, element, style, shape, font, size, code_point);
		return error;
	}

	/* The outline, each contour a closed subpath. */
	units_per_em = 0U;
	error = svg_glyph_read(system, font, code_point, &text->glyphs, &outline, &units_per_em);
	if (error == ENOMEM)
		return ENOMEM;
	if (error == 0 && units_per_em != 0U) {
		place[0] = text->x + text->shift;
		place[1] = text->y + text->drop;
		place[2] = size / (float)units_per_em;
		from = 0U;
		for (contour = 0; contour < outline.contour_count && error == 0; contour++) {
			if (outline.contour_ends[contour] >= outline.point_count || outline.contour_ends[contour] < from)
				break;
			error = svg_glyph_contour(shape, text->matrix, outline.points + from, outline.contour_ends[contour] + 1U - from, place);
			from = outline.contour_ends[contour] + 1U;
		}
	}
	return error == ENOMEM ? ENOMEM : 0;
}

/*
 * Finds how far below the pen's y a style's font puts its alphabetic
 * baseline, so that the baseline its style names is on the y: half the
 * x-height for middle, the middle of the ascent and descent for central, 0.8
 * and 0.5 of the ascent for hanging and mathematical, the ascent and the
 * descent for the edges.
 */
static float
svg_text_drop(
	struct text_system *system,
	const struct text_font *font,
	const struct text_metrics *vertical,
	const struct svg_style *style)
{
	struct text_glyph glyph;
	enum svg_baseline baseline;
	float scale;

	scale = style->font_size / font->size;
	baseline = style->align != SVG_BASELINE_AUTO ? style->align : style->baseline;
	switch (baseline) {
	case SVG_BASELINE_MIDDLE:
		if (text_glyph(system, font, 'x', 0, &glyph) == 0 && glyph.top > 0)
			return (float)glyph.top * scale / 2.0f;
		return style->font_size / 4.0f;
	case SVG_BASELINE_CENTRAL:
		return (float)(vertical->ascent - vertical->descent) * scale / 2.0f;
	case SVG_BASELINE_HANGING:
		return (float)vertical->ascent * scale * 0.8f;
	case SVG_BASELINE_MATHEMATICAL:
		return (float)vertical->ascent * scale * 0.5f;
	case SVG_BASELINE_TOP:
		return (float)vertical->ascent * scale;
	case SVG_BASELINE_IDEOGRAPHIC:
	case SVG_BASELINE_BOTTOM:
		return -(float)vertical->descent * scale;
	default:
		return 0.0f;
	}
}

/* Reads an element's xml:space: 1 for preserve, 0 for default, else what it inherits. */
static int
svg_text_preserve(
	const struct dom_element *element,
	int inherited)
{
	struct wb_buffer buffer;
	const char *value;
	size_t index;
	int preserve;

	preserve = inherited;
	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].ns != DOM_NS_XML || !svg_same_name(element->attributes[index].name, "space"))
			continue;
		wb_buffer_init(&buffer);
		if (vm_string_to_utf8(element->attributes[index].value, &buffer) == 0) {
			value = wb_buffer_string(&buffer);
			if (strcmp(value, "preserve") == 0)
				preserve = 1;
			else if (strcmp(value, "default") == 0)
				preserve = 0;
		}
		wb_buffer_release(&buffer);
		break;
	}
	return preserve;
}

/*
 * Picks the font a text element's style draws with, as the layout picks one
 * (layout_font_of): the default face, then the document's web fonts of the
 * style's families before it.  A style without a computed one (an SVG
 * image's without sheets) keeps the default face.
 */
static void
svg_text_font(
	const struct svg_run *run,
	const struct svg_style *style,
	struct text_font *font)
{
	const void *families[CSS_FAMILIES_MAX];
	const struct css_style *computed;
	struct text_variation variation;
	uint64_t serial;
	float optical;
	float size;
	int language;
	int count;
	int index;

	/* The default face of the style's size and weight. */
	size = style->font_size;
	if (size > SVG_FONT_MAX)
		size = SVG_FONT_MAX;
	text_select_font(run->text, style->monospace, size, style->font_weight, font);

	/* The language picks the forms of the kanji: the computed style's (it inherits from the page), else the picture's own. */
	language = style->language;
	if (style->css != NULL)
		language = style->css->language;
	if (language != CSS_LANGUAGE_DEFAULT)
		font->japanese = language == CSS_LANGUAGE_JAPANESE;

	/* Without a computed style or a declared face there is no web font to pick. */
	computed = style->css;
	if (computed == NULL)
		return;
	font->slant = computed->font_italic;
	layout_font_features(computed, font);
	count = text_family_count(run->text);
	if (count == 0)
		return;

	/* The families of the list draw before the default face, in the list's order; a generic family (NULL) is the default face in its place. */
	for (index = 0; index < computed->family_count; index++) {
		families[index] = computed->families[index];
		if (((computed->family_generics >> index) & 1U) != 0)
			families[index] = NULL;
	}
	optical = 0.0f;
	if ((computed->font_non_shorthand & CSS_FONT_OPTICAL_NONE) == 0)
		optical = layout_optical_size(computed->font_size);
	layout_font_variation(computed->font_stretch, optical, computed->font_variation_settings, &variation);
	(void)text_select_families(run->text, run->font_scope, families, (size_t)computed->family_count, computed->font_palettes, style->font_weight, computed->font_italic, &variation, font, &serial);
}

/*
 * Writes the characters a text node draws into units (UTF-16, room for one
 * unit more than the node has), its white space collapsed as the text's:
 * newlines and tabs are spaces, and a run of spaces is one, written only
 * before a character that follows it, unless preserve keeps each space.
 * A search (text->sources not NULL) also gets where each unit comes from, the
 * first space of a run for the run.  Returns the number of units written.
 */
static size_t
svg_text_collapse(
	struct svg_text *text,
	const struct wb_units *data,
	int preserve,
	uint16_t *units)
{
	uint32_t code_point;
	size_t index;
	size_t count;
	size_t used;
	size_t from;
	size_t place;

	/* Goes over the node's characters, a surrogate pair as one. */
	count = 0;
	for (index = 0; index < data->length; index += used) {
		used = wb_utf16_decode(data->data + index, data->length - index, &code_point);
		if (code_point == 0x0aU || code_point == 0x0dU || code_point == 0x09U)
			code_point = 0x20U;
		if (!preserve && code_point == 0x20U) {
			if (!text->space) {
				text->held.node = text->node;
				text->held.offset = index;
			}
			text->space = text->started;
			continue;
		}

		/* A space held from the characters before goes first. */
		if (text->space) {
			if (text->sources != NULL)
				text->sources[count] = text->held;
			units[count++] = 0x20U;
		}
		text->space = 0;
		text->started = 1;
		from = count;
		count += wb_utf16_encode(code_point, units + count);

		/* Where the character's units come from. */
		for (place = from; text->sources != NULL && place < count; place++) {
			text->sources[place].node = text->node;
			text->sources[place].offset = index + (place - from);
		}
	}

	/* Succeeded: the units are written. */
	return count;
}

/*
 * Lays out the characters of a text node with an element's style (the
 * element the text is in: a <text>, <tspan> or <a>), and draws them with its
 * paints.  White space is collapsed: newlines and tabs are spaces, spaces in
 * a row are one, and those at the start and the end of the whole text go,
 * unless xml:space or CSS white-space preserves them.  The characters left are
 * drawn by the glyphs a walk over them gives (a ligature of the font's one
 * glyph).
 */
static int
svg_text_chars(
	struct svg_text *text,
	const struct dom_element *element,
	const struct svg_style *style,
	const struct wb_units *data)
{
	struct svg_shape shape;
	struct svg_style filled;
	struct text_font font;
	struct text_metrics vertical;
	struct text_shape_walk walk;
	struct text_shaped shaped;
	struct text_system *system;
	uint16_t *units;
	size_t count;
	size_t at;
	int preserve;
	int more;
	int error;

	/* Text without fonts, or of no size, has nothing to draw. */
	system = text->run->text;
	if (system == NULL) {
		if (text->box_mode)
			text->run->box_unknown = 1;
		return 0;
	}
	if (style->font_size <= 0.0f || data->length == 0U)
		return 0;
	svg_text_font(text->run, style, &font);
	if (font.size <= 0.0f || text_font_metrics(system, &font, &vertical) != 0) {
		if (text->box_mode)
			text->run->box_unknown = 1;
		return 0;
	}
	text->drop = svg_text_drop(system, &font, &vertical, style);

	/* The characters as they are drawn: each collapsed character takes at most its own place, and a space held from before one more. */
	units = malloc((data->length + 1U) * sizeof(*units));
	if (units == NULL)
		return ENOMEM;

	/* A search also takes where each of them comes from; a hidden text, and one drawn for a use or a clip path, is not looked at. */
	if (text->run->near != NULL && !text->measure && !style->invisible && text->run->use_count == 0 && text->run->clip_count == 0) {
		text->sources = malloc((data->length + 1U) * sizeof(*text->sources));
		if (text->sources == NULL) {
			free(units);
			return ENOMEM;
		}
	}
	preserve = text->preserve;
	if (style->css != NULL && css_white_space_preserves(style->css->white_space))
		preserve = 1;
	count = svg_text_collapse(text, data, preserve, units);

	/* Each glyph of them in turn. */
	memset(&shape, 0, sizeof(shape));
	error = 0;
	text_shape_begin(&walk, system, &font, units, count, 0, count, 0U);
	while (error == 0) {
		more = text_shape_next(&walk, &shaped);
		if (more <= 0)
			break;

		/* A glyph of characters is placed by the lists; one left over from them follows the pen. */
		if (shaped.units > 0U)
			error = svg_text_step(text, style);
		if (error == 0)
			error = svg_text_glyph(text, element, style, &shape, &font, &vertical, style->font_size, &walk, &shaped);

		/* The characters it covers, a surrogate pair as one. */
		for (at = shaped.offset; at < shaped.offset + shaped.units; at++) {
			if (at > 0U && units[at] >= 0xdc00U && units[at] <= 0xdfffU && units[at - 1U] >= 0xd800U && units[at - 1U] <= 0xdbffU)
				continue;
			text->index++;
		}
	}

	/* Drawn with the element's paints. */
	if (error == 0 && !text->measure && !text->box_mode && shape.count >= 2U) {
		filled = *style;
		filled.rule = SVG_NONZERO;
		error = svg_paint_shape(text->canvas, element, &shape, text->matrix, &filled);
	}
	free(shape.points);
	free(units);
	free(text->sources);
	text->sources = NULL;
	return error;
}

/* Lays out what is inside a <text>, <tspan> or <a> of a text: its text nodes, and its <tspan> and <a> children with their own styles and positions. */
static int
svg_text_children(
	struct svg_text *text,
	const struct dom_element *element,
	const struct svg_style *style,
	int depth)
{
	const struct dom_node *child;
	const struct dom_element *inner;
	const struct css_style *computed;
	struct css_style *copy;
	struct svg_style own;
	struct svg_text_lists lists;
	size_t begin;
	int preserve;
	int hidden;
	int tspan;
	int reading;
	int held;
	int error;

	if (depth > SVG_DEPTH)
		return 0;
	copy = NULL;
	error = 0;
	for (child = element->node.first_child; child != NULL; child = child->next) {
		if (text->box_mode) {
			if (text->run->box_visits >= SVG_VISITS_MAX) {
				text->run->box_unknown = 1;
				break;
			}
			text->run->box_visits++;
		} else if (!svg_visit(text->run)) {
			break;
		}
		if (child->type == DOM_TEXT || child->type == DOM_CDATA_SECTION) {
			text->node = child;
			error = svg_text_chars(text, element, style, &((const struct dom_character_data *)child)->data);
			if (error != 0)
				break;
			continue;
		}
		if (child->type != DOM_ELEMENT)
			continue;
		inner = (const struct dom_element *)child;
		if (inner->ns != DOM_NS_SVG || !(svg_name_is(inner, "tspan") || svg_name_is(inner, "a")))
			continue;

		/* Its style over the text's. */
		own = *style;
		hidden = 0;
		svg_style_read(inner, &own, &hidden, 0);
		computed = svg_css_of(text->run, inner, style->css, &copy, &own.css);
		if (computed != NULL)
			svg_css_apply(&own, inner->node.document, computed, &hidden);
		if (hidden)
			continue;
		if (!text->box_mode)
			svg_style_clip(text->run, &own);

		/* A dominant-baseline of auto inside a text is the baseline of the element it is in. */
		if (own.baseline == SVG_BASELINE_AUTO)
			own.baseline = style->baseline;
		/* A tspan's lists place its characters; an <a> has none. */
		tspan = svg_name_is(inner, "tspan");
		if (tspan)
			error = svg_text_lists_enter(text, inner, own.font_size, &lists);
		/* The element script asks about: its characters are those recorded while it is laid out. */
		reading = 0;
		begin = 0U;
		held = 0;
		if (text->chars != NULL && !text->measure && inner == text->chars->reader) {
			reading = 1;
			begin = text->chars->count;
			held = text->space;
		}
		if (error == 0) {
			preserve = text->preserve;
			text->preserve = svg_text_preserve(inner, preserve);
			error = svg_text_children(text, inner, &own, depth + 1);
			text->preserve = preserve;
		}

		/* A space held on the way in is the element's before; one held on the way out is this one's, written before the next character. */
		if (reading) {
			text->chars->first = begin;
			text->chars->last = text->chars->count;
			if (held && text->chars->count > begin)
				text->chars->first = begin + 1U;
			text->spill = text->space && (!held || text->chars->count > begin);
		}
		if (tspan)
			svg_text_lists_leave(text, &lists);
		if (error != 0)
			break;
	}
	free(copy);
	return error;
}

/*
 * Lays out a <text> element: a pass that measures the chunks, when
 * text-anchor may move one, then the pass that draws, boxes or hits it.
 * Returns 0 or an errno.
 */
static int
svg_text_layout(
	struct svg_text *text,
	const struct dom_element *element,
	const struct svg_style *style)
{
	const struct dom_node *child;
	struct svg_text_lists lists;
	struct svg_text_chunk *last;
	int error;

	/* The element's lists, and the white space it keeps. */
	wb_vector_init(&text->chunks, sizeof(struct svg_text_chunk));
	text->preserve = svg_text_preserve(element, 0);
	error = svg_text_lists_enter(text, element, style->font_size, &lists);

	/* An element child may anchor a chunk of its own. */
	for (child = element->node.first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT)
			break;
	}

	/* Measures the advance of each chunk when text-anchor may shift the text. */
	if (error == 0 && (style->anchor != 0 || child != NULL)) {
		text->measure = 1;
		error = svg_text_children(text, element, style, 0);
		if (error == 0 && text->chunk > 0U) {
			last = wb_vector_at(&text->chunks, text->chunk - 1U);
			last->width = text->x - last->start;
		}
	}

	/* Runs the main pass from the start again, with the chunks' shifts applied. */
	if (error == 0) {
		text->measure = 0;
		text->x = 0.0f;
		text->y = 0.0f;
		text->shift = 0.0f;
		text->started = 0;
		text->space = 0;
		text->chunk = 0U;
		text->index = 0U;
		/* Only this pass records; a text laid out again records afresh. */
		if (text->chars != NULL) {
			text->chars->count = 0U;
			text->chars->first = 0U;
			text->chars->last = 0U;
		}
		error = svg_text_children(text, element, style, 0);
	}

	/* The range of the characters asked for: all of them for the <text>, else its element's with a space of its that came after it. */
	if (error == 0 && text->chars != NULL) {
		if (text->chars->reader == element) {
			text->chars->first = 0U;
			text->chars->last = text->chars->count;
		} else if (text->spill && text->chars->count > text->chars->last) {
			text->chars->last++;
		}
	}
	svg_text_lists_leave(text, &lists);
	wb_vector_release(&text->chunks);
	return error;
}

/*
 * Draws a <text>: its characters in the font its style gives, each placed by
 * the x, y, dx, dy and rotate lists of the <text> and its <tspan> (else after
 * the one before), each chunk moved along the baseline by text-anchor, filled
 * and stroked with its paints.  The baseline is moved by dominant-baseline and
 * alignment-baseline; spaces are kept when xml:space of the <text> or of a
 * <tspan> is "preserve" (a <g>'s is not inherited) or CSS white-space keeps
 * them, and folded otherwise; CDATA sections are text.  Text on a path,
 * shaping is not done past what text_shape_next gives.
 */
static int
svg_draw_text(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style)
{
	struct svg_text text;
	int error;

	/* The drawing has a <text>: one that shows nothing now may show with other fonts. */
	canvas->run->has_text = 1;

	/* Nothing to draw without fonts or paints. */
	if (canvas->run->text == NULL || (style->fill_none && style->stroke_none))
		return 0;

	/* Lays out and paints the text. */
	memset(&text, 0, sizeof(text));
	text.canvas = canvas;
	text.run = canvas->run;
	text.matrix = matrix;
	text.base = matrix;
	error = svg_text_layout(&text, element, style);
	free(text.glyphs.points);
	free(text.glyphs.ends);
	return error;
}

/* Computes the user-space bounding box of a <text> element from its character cells. */
static int
svg_text_box(
	struct svg_run *run,
	const struct dom_element *element,
	const struct svg_style *style,
	float box[4],
	int *has)
{
	struct svg_text text;
	int error;

	*has = 0;

	/* Without a font system the text bounding box cannot be determined. */
	if (run == NULL || run->text == NULL) {
		if (run != NULL)
			run->box_unknown = 1;
		return 0;
	}
	run->has_text = 1;

	/* Lays out the text in box-collection mode without skipping unpainted text; the text script looks for records its characters. */
	memset(&text, 0, sizeof(text));
	text.run = run;
	text.box_mode = 1;
	if (run->find == element)
		text.chars = run->chars;
	error = svg_text_layout(&text, element, style);
	free(text.glyphs.points);
	free(text.glyphs.ends);
	if (error != 0)
		return error;
	if (text.box_has) {
		box[0] = text.box_bounds[0];
		box[1] = text.box_bounds[1];
		box[2] = text.box_bounds[2] - text.box_bounds[0];
		box[3] = text.box_bounds[3] - text.box_bounds[1];
		*has = 1;
	}
	return 0;
}

/* Keeps the paint that follows a url() in a fill or stroke value (a color or currentColor; none is no fallback); 0 when there is none. */
static int
svg_paint_fallback(
	const char *value,
	uint32_t *color,
	int *current)
{
	const char *cursor;
	uint32_t parsed;
	int is_current;
	int none;

	cursor = strchr(value, ')');
	if (cursor == NULL)
		return 0;
	cursor++;
	while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\r')
		cursor++;
	if (*cursor == '\0')
		return 0;
	if (!svg_parse_color(cursor, &parsed, &none, &is_current) || none)
		return 0;
	*current = is_current;
	if (!is_current)
		*color = parsed;
	return 1;
}

/* Finds the user-space bounding box of a shape (x, y, width, height) from its device-space points; all zero when the matrix has no inverse. */
static void
svg_shape_user_bbox(
	const struct svg_shape *shape,
	const struct svg_matrix *matrix,
	float bbox[4])
{
	struct svg_matrix inverse;
	size_t index;
	float x;
	float y;
	float min_x;
	float min_y;
	float max_x;
	float max_y;

	bbox[0] = 0.0f;
	bbox[1] = 0.0f;
	bbox[2] = 0.0f;
	bbox[3] = 0.0f;
	if (shape->count == 0U || !svg_matrix_invert(matrix, &inverse))
		return;
	min_x = 0.0f;
	min_y = 0.0f;
	max_x = 0.0f;
	max_y = 0.0f;
	for (index = 0; index < shape->count; index++) {
		x = inverse.a * shape->points[index].x + inverse.c * shape->points[index].y + inverse.e;
		y = inverse.b * shape->points[index].x + inverse.d * shape->points[index].y + inverse.f;
		if (index == 0U || x < min_x)
			min_x = x;
		if (index == 0U || x > max_x)
			max_x = x;
		if (index == 0U || y < min_y)
			min_y = y;
		if (index == 0U || y > max_y)
			max_y = y;
	}
	bbox[0] = min_x;
	bbox[1] = min_y;
	bbox[2] = max_x - min_x;
	bbox[3] = max_y - min_y;
}

/* Tells whether an element is a gradient (the kind: 0 linear, 1 radial); -1 when it is not. */
static int
svg_gradient_kind(
	const struct dom_element *element)
{
	if (svg_name_is(element, "linearGradient"))
		return 0;
	if (svg_name_is(element, "radialGradient"))
		return 1;
	return -1;
}

/* Resolves the font-size in user units of a paint server element (from CSS when present, else by inheriting attributes). */
static float
svg_server_font_size(
	struct svg_run *run,
	const struct dom_element *element)
{
	const struct dom_element *ancestors[SVG_DEPTH];
	const struct css_style *computed;
	const struct dom_node *up;
	struct svg_style style;
	float zoom_eff;
	float size;
	int hidden;
	int count;
	int error;

	/* Without an element, the initial font size applies. */
	if (element == NULL)
		return 16.0f;

	/* Uses the element's computed CSS font-size when CSS is active. */
	if (run != NULL && run->scratch != NULL) {
		error = svg_css_style(run, (struct dom_element *)element, run->scratch, &computed);
		if (error == 0 && computed != NULL) {
			zoom_eff = computed->zoom_eff > 0.0f ? computed->zoom_eff : 1.0f;
			size = computed->font_size / zoom_eff;
			if (size > 0.0f && isfinite(size))
				return size;
		}
	}

	/* Without CSS, walks ancestors from outermost down to resolve inherited font-size. */
	memset(&style, 0, sizeof(style));
	style.font_size = 16.0f;
	hidden = 0;
	count = 0;
	for (up = element->node.parent;
	     up != NULL && up->type == DOM_ELEMENT && count < SVG_DEPTH;
	     up = up->parent) {
		ancestors[count] = (const struct dom_element *)up;
		count++;
	}
	while (count > 0) {
		count--;
		svg_style_read(ancestors[count], &style, &hidden, 0);
	}
	svg_style_read(element, &style, &hidden, 0);
	if (style.font_size > 0.0f && isfinite(style.font_size))
		return style.font_size;

	/* Falls back to the initial 16px font size. */
	return 16.0f;
}

/* Finds an attribute in the first element of a template chain that has it, among those of the kind (-1: any); NULL when none does. The text is in the buffer and the owning element is reported through owner when non-NULL. */
static const char *
svg_chain_attribute(
	const struct dom_element *const *chain,
	unsigned count,
	int kind,
	const char *name,
	struct wb_buffer *buffer,
	const struct dom_element **owner)
{
	const char *text;
	unsigned index;

	/* Checks each template element in chain order. */
	for (index = 0; index < count; index++) {
		if (kind >= 0 && svg_gradient_kind(chain[index]) != kind)
			continue;
		text = svg_attribute(chain[index], name, buffer);
		if (text != NULL) {
			if (owner != NULL)
				*owner = chain[index];
			return text;
		}
		wb_buffer_release(buffer);
		wb_buffer_init(buffer);
	}

	/* No element in the chain declares the attribute. */
	return NULL;
}

/* Tells whether any element of a template chain of the kind has the attribute. */
static int
svg_chain_has(
	const struct dom_element *const *chain,
	unsigned count,
	int kind,
	const char *name)
{
	struct wb_buffer buffer;
	int has;

	wb_buffer_init(&buffer);
	has = svg_chain_attribute(chain, count, kind, name, &buffer, NULL) != NULL;
	wb_buffer_release(&buffer);
	return has;
}

/* Reads one coordinate of a gradient or a pattern: a number or percentage as a fraction in the box's units, a length in the user space otherwise (axis: "x", "y" or "r"); the default is text. */
static float
svg_gradient_coordinate(
	struct svg_run *run,
	const struct dom_element *const *chain,
	unsigned count,
	int kind,
	const char *name,
	const char *axis,
	int user_space,
	const char *fallback)
{
	const struct dom_element *owner;
	struct wb_buffer buffer;
	const char *text;
	const char *cursor;
	float font_size;
	float value;
	int valid;

	/* Finds the attribute and the template element that declared it. */
	owner = NULL;
	wb_buffer_init(&buffer);
	text = svg_chain_attribute(chain, count, kind, name, &buffer, &owner);
	if (text == NULL) {
		text = fallback;
		owner = count > 0U ? chain[0] : NULL;
	}
	value = 0.0f;
	if (user_space) {
		font_size = svg_server_font_size(run, owner);
		value = svg_length(text, font_size, &valid);
		if (!valid)
			value = svg_percent_length(text, axis, 0.0f);
	} else {
		cursor = text;
		if (svg_lone_number(&cursor, &value) && *cursor == '%')
			value /= 100.0f;
	}
	wb_buffer_release(&buffer);

	/* Succeeded: the resolved coordinate value. */
	return value;
}

/* Reads a number or a percentage (as a fraction) that stands alone: only white space around it. */
static int
svg_fraction(
	const char *text,
	float *value)
{
	const char *cursor;

	cursor = text;
	if (!svg_lone_number(&cursor, value))
		return 0;
	if (*cursor == '%') {
		*value /= 100.0f;
		cursor++;
	}
	while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\f' || *cursor == '\r')
		cursor++;
	return *cursor == '\0';
}

/*
 * Reads a stop's color, opacity and offset into straight r, g, b and a; the
 * offset is no less than the previous one.  The color and opacity are its
 * computed style's (NULL: its attributes', then its style attribute's).
 */
static void
svg_gradient_stop(
	const struct dom_element *stop,
	const struct css_style *computed,
	uint32_t current_color,
	float *offset,
	float rgba[4])
{
	const struct dom_node *up;
	struct wb_buffer buffer;
	struct wb_buffer holder;
	const char *text;
	const char *value;
	const char *cursor;
	uint32_t color;
	uint32_t parsed;
	float opacity;
	float number;
	int current;
	int is_current;
	int none;
	int pass;

	color = 0xff000000U;
	current = 0;
	opacity = 1.0f;
	for (pass = 0; computed == NULL && pass < 2; pass++) {
		wb_buffer_init(&buffer);
		value = pass == 0 ? svg_attribute(stop, "stop-color", &buffer) : svg_style_declaration(stop, "stop-color", &buffer);
		if (value != NULL && svg_parse_color(value, &parsed, &none, &is_current) && !none) {
			current = is_current;
			if (!is_current)
				color = parsed;
		}
		wb_buffer_release(&buffer);
	}

	/* currentColor is the color of the stop, or of the nearest ancestor that gives one, else the element's. */
	if (current) {
		color = current_color;
		for (up = &stop->node; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
			wb_buffer_init(&holder);
			cursor = svg_attribute((const struct dom_element *)up, "color", &holder);
			if (cursor != NULL && svg_parse_color(cursor, &parsed, &none, &is_current) && !none && !is_current) {
				color = parsed;
				wb_buffer_release(&holder);
				break;
			}
			wb_buffer_release(&holder);
		}
	}

	/* The opacity: stop-opacity, a number or a percentage. */
	for (pass = 0; computed == NULL && pass < 2; pass++) {
		wb_buffer_init(&buffer);
		value = pass == 0 ? svg_attribute(stop, "stop-opacity", &buffer) : svg_style_declaration(stop, "stop-opacity", &buffer);
		if (value != NULL && svg_fraction(value, &number)) {
			if (number < 0.0f)
				number = 0.0f;
			if (number > 1.0f)
				number = 1.0f;
			opacity = number;
		}
		wb_buffer_release(&buffer);
	}

	/* The computed style, where the sheets, the style attribute and the attributes meet, gives both when there is one. */
	if (computed != NULL) {
		color = computed->stop_color;
		opacity = computed->stop_opacity;
	}

	/* The offset: a number or a percentage, kept inside [0, 1] and no less than the one before; anything else is 0. */
	number = 0.0f;
	wb_buffer_init(&buffer);
	text = svg_attribute(stop, "offset", &buffer);
	if (text != NULL && !svg_fraction(text, &number))
		number = 0.0f;
	wb_buffer_release(&buffer);
	if (!(number >= 0.0f))
		number = 0.0f;
	if (number > 1.0f)
		number = 1.0f;
	if (number < *offset)
		number = *offset;
	*offset = number;
	rgba[0] = (float)((color >> 16) & 0xffU) / 255.0f;
	rgba[1] = (float)((color >> 8) & 0xffU) / 255.0f;
	rgba[2] = (float)(color & 0xffU) / 255.0f;
	rgba[3] = (float)(color >> 24) / 255.0f * opacity;
}

/*
 * Works out what a paint server reference paints: the gradient it names (its
 * href chain's attributes and stops merged, its geometry in the gradient's own
 * space) with the matrix that leads from the gradient's space to the device;
 * a single color for a gradient of one stop; nothing for a gradient of none; or
 * invalid for a reference that names no gradient, or a bounding-box gradient
 * of a shape with no area (that paints its fallback).  The bbox is the
 * shape's x, y, width and height in its user space.
 */
static enum svg_server
svg_gradient_resolve(
	struct svg_run *run,
	const struct dom_element *root,
	const struct dom_element *named,
	uint32_t current_color,
	const float bbox[4],
	const struct svg_matrix *matrix,
	struct svg_gradient *gradient,
	struct svg_matrix *inverse,
	uint32_t *solid)
{
	const struct dom_element *chain[SVG_TEMPLATES_MAX];
	const struct dom_element *stops;
	const struct dom_node *child;
	const struct css_style *computed;
	struct wb_buffer buffer;
	struct svg_matrix transform;
	struct svg_matrix local;
	struct svg_matrix placed;
	struct svg_matrix total;
	const char *text;
	unsigned count;
	unsigned index;
	float offset;
	float rgba[4];
	float dx;
	float dy;
	float distance;
	int user_space;
	int radial;

	/* The gradient the reference names, if it is one. */
	radial = -1;
	if (named != NULL)
		radial = svg_gradient_kind(named);
	if (radial < 0)
		return SVG_SERVER_INVALID;

	/* The template chain: this gradient, then the one its href names, and so on. */
	count = svg_template_chain(root, named, svg_is_gradient, chain);

	/* Its units, transform and spread: the first of the chain that gives one. */
	user_space = svg_chain_says(chain, count, "gradientUnits", "userSpaceOnUse");
	svg_chain_transform(run, chain, count, "gradientTransform", &transform);
	memset(gradient, 0, sizeof(*gradient));
	gradient->radial = radial;
	wb_buffer_init(&buffer);
	text = svg_chain_attribute(chain, count, -1, "spreadMethod", &buffer, NULL);
	if (text != NULL && strncmp(text, "reflect", 7) == 0)
		gradient->spread = 1;
	else if (text != NULL && strncmp(text, "repeat", 6) == 0)
		gradient->spread = 2;
	wb_buffer_release(&buffer);

	/* The stops: those of the first of the chain that has any. */
	stops = NULL;
	for (index = 0; index < count && stops == NULL; index++) {
		for (child = chain[index]->node.first_child; child != NULL; child = child->next) {
			if (child->type == DOM_ELEMENT && svg_name_is((const struct dom_element *)child, "stop")) {
				stops = chain[index];
				break;
			}
		}
	}
	offset = 0.0f;
	if (stops != NULL) {
		for (child = stops->node.first_child; child != NULL && gradient->count < SVG_GRADIENT_STOPS; child = child->next) {
			if (child->type != DOM_ELEMENT || !svg_name_is((const struct dom_element *)child, "stop"))
				continue;
			if (run->scratch == NULL || svg_css_style(run, (struct dom_element *)child, run->scratch, &computed) != 0)
				computed = NULL;
			svg_gradient_stop((const struct dom_element *)child, computed, current_color, &offset, rgba);
			gradient->offsets[gradient->count] = offset;
			memcpy(gradient->colors[gradient->count], rgba, sizeof(rgba));
			gradient->count++;
		}
	}
	if (gradient->count == 0U)
		return SVG_SERVER_NONE;
	if (gradient->count == 1U) {
		*solid = ((uint32_t)(gradient->colors[0][3] * 255.0f + 0.5f) << 24) |
		    ((uint32_t)(gradient->colors[0][0] * 255.0f + 0.5f) << 16) |
		    ((uint32_t)(gradient->colors[0][1] * 255.0f + 0.5f) << 8) |
		    (uint32_t)(gradient->colors[0][2] * 255.0f + 0.5f);
		return SVG_SERVER_SOLID;
	}

	/* A bounding-box gradient of a shape with no area is invalid. */
	if (!user_space && (!(bbox[2] > 0.0f) || !(bbox[3] > 0.0f)))
		return SVG_SERVER_INVALID;

	/* The geometry. */
	if (!radial) {
		gradient->x1 = svg_gradient_coordinate(run, chain, count, 0, "x1", "x", user_space, "0%");
		gradient->y1 = svg_gradient_coordinate(run, chain, count, 0, "y1", "y", user_space, "0%");
		gradient->x2 = svg_gradient_coordinate(run, chain, count, 0, "x2", "x", user_space, "100%");
		gradient->y2 = svg_gradient_coordinate(run, chain, count, 0, "y2", "y", user_space, "0%");
	} else {
		gradient->cx = svg_gradient_coordinate(run, chain, count, 1, "cx", "x", user_space, "50%");
		gradient->cy = svg_gradient_coordinate(run, chain, count, 1, "cy", "y", user_space, "50%");
		gradient->r = svg_gradient_coordinate(run, chain, count, 1, "r", "r", user_space, "50%");
		gradient->fx = svg_chain_has(chain, count, 1, "fx") ?
		    svg_gradient_coordinate(run, chain, count, 1, "fx", "x", user_space, "0") : gradient->cx;
		gradient->fy = svg_chain_has(chain, count, 1, "fy") ?
		    svg_gradient_coordinate(run, chain, count, 1, "fy", "y", user_space, "0") : gradient->cy;

		/* A focus outside the circle is moved to just inside it. */
		dx = gradient->fx - gradient->cx;
		dy = gradient->fy - gradient->cy;
		distance = sqrtf(dx * dx + dy * dy);
		if (gradient->r > 0.0f && distance > 0.99f * gradient->r) {
			gradient->fx = gradient->cx + dx * 0.99f * gradient->r / distance;
			gradient->fy = gradient->cy + dy * 0.99f * gradient->r / distance;
		}
	}

	/* The matrix from the gradient's space to the device: the shape's, the bounding box's, the gradient's own. */
	placed = *matrix;
	if (!user_space) {
		local.a = bbox[2];
		local.b = 0.0f;
		local.c = 0.0f;
		local.d = bbox[3];
		local.e = bbox[0];
		local.f = bbox[1];
		svg_matrix_multiply(&placed, matrix, &local);
	}
	svg_matrix_multiply(&total, &placed, &transform);
	if (!svg_matrix_invert(&total, inverse))
		return SVG_SERVER_INVALID;
	return SVG_SERVER_GRADIENT;
}

/* Takes a paint server and the ones its href templates name, each of the kind, in turn (at most SVG_TEMPLATES_MAX, none twice). */
static unsigned
svg_template_chain(
	const struct dom_element *root,
	const struct dom_element *named,
	int (*is_kind)(const struct dom_element *element),
	const struct dom_element **chain)
{
	const struct dom_element *next;
	struct wb_buffer buffer;
	const char *text;
	unsigned count;
	unsigned index;
	int kind;

	/* The element itself, then each one its href names. */
	chain[0] = named;
	count = 1;
	while (count < SVG_TEMPLATES_MAX) {
		wb_buffer_init(&buffer);
		text = svg_href(chain[count - 1U], &buffer);
		next = NULL;
		if (text != NULL && text[0] == '#')
			next = svg_find_fragment(&root->node, text + 1);
		wb_buffer_release(&buffer);
		if (next == NULL)
			break;
		kind = is_kind(next);
		if (!kind)
			break;

		/* A chain that comes round ends there. */
		for (index = 0; index < count; index++) {
			if (chain[index] == next)
				break;
		}
		if (index < count)
			break;
		chain[count++] = next;
	}

	/* Succeeded: how many the chain has. */
	return count;
}

/* Tells whether an element is a linear or a radial gradient. */
static int
svg_is_gradient(
	const struct dom_element *element)
{
	return svg_gradient_kind(element) >= 0;
}

/* Tells whether an element is an SVG pattern. */
static int
svg_is_pattern(
	const struct dom_element *element)
{
	if (element->ns != DOM_NS_SVG)
		return 0;
	return svg_name_is(element, "pattern");
}

/* Tells whether the first element of a template chain that has an attribute starts it with a value. */
static int
svg_chain_says(
	const struct dom_element *const *chain,
	unsigned count,
	const char *name,
	const char *value)
{
	struct wb_buffer buffer;
	const char *text;
	size_t length;
	int apart;
	int says;

	/* The attribute, compared with the value. */
	wb_buffer_init(&buffer);
	text = svg_chain_attribute(chain, count, -1, name, &buffer, NULL);
	apart = 1;
	length = strlen(value);
	if (text != NULL)
		apart = strncmp(text, value, length);
	says = !apart;
	wb_buffer_release(&buffer);
	return says;
}

/* Reads the transform of the first element of a template chain that has a CSS transform or the transform attribute; the identity when none does or it is not valid. */
static void
svg_chain_transform(
	struct svg_run *run,
	const struct dom_element *const *chain,
	unsigned count,
	const char *name,
	struct svg_matrix *transform)
{
	const struct css_style *computed;
	struct wb_buffer buffer;
	struct svg_matrix local;
	const char *text;
	float zoom_eff;
	float font_size;
	unsigned index;
	int valid;
	int error;

	/* The identity first. */
	transform->a = 1.0f;
	transform->b = 0.0f;
	transform->c = 0.0f;
	transform->d = 1.0f;
	transform->e = 0.0f;
	transform->f = 0.0f;

	/* Checks each template element in chain order: CSS transform before the transform attribute. */
	for (index = 0; index < count; index++) {
		if (run != NULL && run->scratch != NULL) {
			error = svg_css_style(run, (struct dom_element *)chain[index], run->scratch, &computed);
			if (error == 0 && computed != NULL &&
			    (computed->transform_op_count > 0 || computed->transform_own != 0)) {
				zoom_eff = computed->zoom_eff > 0.0f ? computed->zoom_eff : 1.0f;
				font_size = computed->font_size / zoom_eff;
				if (!(font_size > 0.0f) || !isfinite(font_size))
					font_size = 16.0f;
				valid = svg_transform_of(chain[index], computed, font_size, &local);
				if (valid)
					*transform = local;
				return;
			}
		}
		wb_buffer_init(&buffer);
		text = svg_attribute(chain[index], name, &buffer);
		if (text != NULL) {
			valid = svg_matrix_parse(text, &local);
			if (valid)
				*transform = local;
			wb_buffer_release(&buffer);
			return;
		}
		wb_buffer_release(&buffer);
	}
}

/*
 * Works out what a fill's or a stroke's url() paints: a pattern (its tile,
 * drawn here or kept from before, and the inverse to its space) or a
 * gradient (its geometry and inverse), else one color, nothing or invalid.
 * margin is how far past the shape's points a stroke reaches in device
 * pixels (0 for a fill).  What is looked up per pixel goes in source; the
 * tile is the caller's to release (svg_tile_release).  Returns 0, or
 * ENOMEM.
 */
static int
svg_paint_server(
	struct svg_canvas *canvas,
	const struct dom_element *root,
	const char *ref,
	uint32_t current_color,
	const float bbox[4],
	const struct svg_matrix *matrix,
	const struct svg_shape *shape,
	float margin,
	struct svg_gradient *gradient,
	struct svg_tile *tile,
	struct svg_source *source,
	uint32_t *solid,
	enum svg_server *server)
{
	const struct dom_element *named;
	int pattern;
	int hidden;
	int error;

	/* The element the reference names. */
	memset(source, 0, sizeof(*source));
	named = svg_find_id(&root->node, ref, 0);
	pattern = 0;
	if (named != NULL)
		pattern = svg_is_pattern(named);

	/* A gradient or a pattern that is display: none paints nothing but the fallback. */
	hidden = 0;
	if (named != NULL && (pattern || svg_gradient_kind(named) >= 0))
		hidden = svg_definition_hidden(canvas->run, named);
	if (hidden) {
		*server = SVG_SERVER_INVALID;
		return 0;
	}

	/* A gradient, or nothing usable. */
	if (!pattern) {
		*server = svg_gradient_resolve(canvas->run, root, named, current_color, bbox, matrix, gradient, &source->inverse, solid);
		if (*server == SVG_SERVER_GRADIENT)
			source->gradient = gradient;
		return 0;
	}

	/* A pattern, its tile drawn here (a hit test and a clip path take its shape alone). */
	error = svg_pattern_resolve(canvas, root, named, bbox, matrix, shape, margin, tile, &source->inverse, server);
	if (error != 0)
		return error;
	if (*server == SVG_SERVER_SOLID)
		*solid = 0xffffffffU;
	if (*server == SVG_SERVER_PATTERN)
		source->tile = tile;

	/* Succeeded: what it paints. */
	return 0;
}

/*
 * Works out what a <pattern> paints a shape with: its tile (its attributes
 * and content, from its href templates where it has none), drawn as large as
 * the shape needs it looked up; the inverse of the transform from the
 * pattern's space; nothing for one with no content, hidden, or being drawn
 * already; invalid for one of no size (that paints the fallback).  Only the
 * tile's one period, or the part of the space the shape covers when that is
 * narrower, is drawn, so that the work does not grow with the number of
 * periods.
 */
static int
svg_pattern_resolve(
	struct svg_canvas *canvas,
	const struct dom_element *root,
	const struct dom_element *named,
	const float bbox[4],
	const struct svg_matrix *matrix,
	const struct svg_shape *shape,
	float margin,
	struct svg_tile *tile,
	struct svg_matrix *inverse,
	enum svg_server *server)
{
	const struct dom_element *chain[SVG_TEMPLATES_MAX];
	struct svg_run *run;
	struct svg_pattern pattern;
	struct svg_matrix transform;
	struct svg_matrix total;
	struct svg_canvas counted;
	struct svg_tile_key key;
	struct svg_kept_tile *kept;
	float device[4];
	float range[4];
	float corner_x;
	float corner_y;
	float x;
	float y;
	float scale_x;
	float scale_y;
	float area;
	float most;
	float shrink;
	unsigned count;
	unsigned index;
	int user_space;
	int viewed;
	int found;
	int allowed;
	int canvases;
	int keep;
	int error;
	int corner;

	/* Nothing until it proves to paint. */
	run = canvas->run;
	memset(tile, 0, sizeof(*tile));

	/* A clip path takes its content's shapes alone, whatever paints them. */
	*server = SVG_SERVER_SOLID;
	if (run->clip_count > run->mask_count)
		return 0;

	/* A pattern is not drawn inside itself (so that patterns naming each other end), nor past the depth. */
	*server = SVG_SERVER_NONE;
	for (index = 0; index < (unsigned)run->pattern_count; index++) {
		if (run->patterns[index] == named)
			return 0;
	}
	if (run->pattern_count >= SVG_PATTERN_DEPTH)
		return 0;

	/* The templates, and the units of its place and of its content. */
	count = svg_template_chain(root, named, svg_is_pattern, chain);
	memset(&pattern, 0, sizeof(pattern));
	pattern.named = named;
	user_space = svg_chain_says(chain, count, "patternUnits", "userSpaceOnUse");
	pattern.boxed = svg_chain_says(chain, count, "patternContentUnits", "objectBoundingBox");
	memcpy(pattern.bbox, bbox, sizeof(pattern.bbox));

	/* One period of the tile; the box's units need a box. */
	pattern.x = svg_gradient_coordinate(run, chain, count, -1, "x", "x", user_space, "0");
	pattern.y = svg_gradient_coordinate(run, chain, count, -1, "y", "y", user_space, "0");
	pattern.width = svg_gradient_coordinate(run, chain, count, -1, "width", "x", user_space, "0");
	pattern.height = svg_gradient_coordinate(run, chain, count, -1, "height", "y", user_space, "0");
	if (!user_space) {
		*server = SVG_SERVER_INVALID;
		if (!(bbox[2] > 0.0f) || !(bbox[3] > 0.0f))
			return 0;
		pattern.x = bbox[0] + pattern.x * bbox[2];
		pattern.y = bbox[1] + pattern.y * bbox[3];
		pattern.width *= bbox[2];
		pattern.height *= bbox[3];
	}
	*server = SVG_SERVER_INVALID;
	if (!(pattern.width > 0.0f) || !(pattern.height > 0.0f) || !isfinite(pattern.width) || !isfinite(pattern.height))
		return 0;
	if (!isfinite(pattern.x) || !isfinite(pattern.y))
		return 0;

	/* A hit test sees the shape alone: the content is not drawn (it would be hit itself). */
	*server = SVG_SERVER_SOLID;
	if (run->hit_mode)
		return 0;

	/* The viewBox of the first template that has one (one of no size paints nothing), and how it fits. */
	*server = SVG_SERVER_NONE;
	for (index = 0; index < count; index++) {
		found = svg_chain_has(&chain[index], 1U, -1, "viewBox");
		if (!found)
			continue;
		viewed = svg_view_box_read(chain[index], pattern.view_box);
		if (viewed < 0)
			return 0;
		pattern.viewed = viewed;
		break;
	}
	for (index = 0; index + 1U < count; index++) {
		found = svg_chain_has(&chain[index], 1U, -1, "preserveAspectRatio");
		if (found)
			break;
	}
	svg_aspect_read(chain[index], &pattern.aspect);

	/* The content: without any there is nothing to paint. */
	pattern.content = svg_pattern_content(chain, count);
	if (pattern.content == NULL)
		return 0;

	/* From the pattern's space to the device, and back. */
	svg_chain_transform(run, chain, count, "patternTransform", &transform);
	svg_matrix_multiply(&total, matrix, &transform);
	*server = SVG_SERVER_INVALID;
	found = svg_matrix_invert(&total, inverse);
	if (!found)
		return 0;

	/* A recording takes no pixels looked up per pixel: it gives way to the CPU's drawing. */
	*server = SVG_SERVER_PATTERN;
	if (canvas->record != NULL)
		return 0;

	/* The device pixels each step of the pattern's space takes. */
	scale_x = hypotf(total.a, total.b);
	scale_y = hypotf(total.c, total.d);
	*server = SVG_SERVER_INVALID;
	if (!(scale_x > 0.0f) || !(scale_y > 0.0f) || !isfinite(scale_x) || !isfinite(scale_y))
		return 0;

	/* The part of the canvas the shape reaches, in the pattern's space, and a step round it. */
	*server = SVG_SERVER_NONE;
	found = svg_shape_device_bounds(shape, canvas->width, canvas->height, margin, device);
	if (!found)
		return 0;
	for (corner = 0; corner < 4; corner++) {
		corner_x = (corner & 1) != 0 ? device[2] : device[0];
		corner_y = (corner & 2) != 0 ? device[3] : device[1];
		x = inverse->a * corner_x + inverse->c * corner_y + inverse->e;
		y = inverse->b * corner_x + inverse->d * corner_y + inverse->f;
		if (corner == 0 || x < range[0])
			range[0] = x;
		if (corner == 0 || x > range[1])
			range[1] = x;
		if (corner == 0 || y < range[2])
			range[2] = y;
		if (corner == 0 || y > range[3])
			range[3] = y;
	}
	range[0] -= 1.0f / scale_x;
	range[1] += 1.0f / scale_x;
	range[2] -= 1.0f / scale_y;
	range[3] += 1.0f / scale_y;
	if (!isfinite(range[1] - range[0]) || !isfinite(range[3] - range[2]))
		return 0;

	/* What is drawn of each axis, and in how many pixels: no more than a few canvases have, or a small tile. */
	svg_pattern_axis(range[0], range[1], pattern.x, pattern.width, scale_x, &tile->x, &tile->across, &tile->width, &tile->repeat_x);
	svg_pattern_axis(range[2], range[3], pattern.y, pattern.height, scale_y, &tile->y, &tile->down, &tile->height, &tile->repeat_y);
	area = (float)tile->width * (float)tile->height;
	most = fminf(fmaxf((float)canvas->width * (float)canvas->height * 4.0f, SVG_TILE_SMALL * SVG_TILE_SMALL), SVG_SHOWN_PIXELS_MAX);
	if (area > most) {
		shrink = sqrtf(most / area);
		tile->width = (int)((float)tile->width * shrink);
		tile->height = (int)((float)tile->height * shrink);
		if (tile->width < 1)
			tile->width = 1;
		if (tile->height < 1)
			tile->height = 1;
	}

	/*
	 * A tile of one period drawn before for the same values is looked up again: only the tiles of patterns drawn by
	 * the picture itself (not inside another pattern or a mask, whose content leaves what is being drawn out).
	 */
	keep = tile->repeat_x && tile->repeat_y && run->pattern_count == 0 && run->clip_count == 0 && run->cover == NULL;
	if (keep) {
		svg_tile_key_of(&key, &pattern, scale_x, scale_y);
		key.fades = run->fades;
		key.uses = run->use_count;
		kept = svg_tile_find(run, &key);
		if (kept != NULL) {
			*tile = kept->tile;
			tile->kept = kept;
			kept->painting++;
			*server = SVG_SERVER_PATTERN;
			return 0;
		}
	}

	/* The periods the pixels lie over. */
	pattern.columns = svg_pattern_periods(pattern.x, pattern.width, tile->x, tile->across, tile->repeat_x, pattern.origin_x);
	pattern.rows = svg_pattern_periods(pattern.y, pattern.height, tile->y, tile->down, tile->repeat_y, pattern.origin_y);
	if (pattern.columns == 0 || pattern.rows == 0)
		return 0;

	/* The pixels count toward the picture's share of layers (two canvases when the periods are drawn apart). */
	memset(&counted, 0, sizeof(counted));
	counted.run = run;
	counted.width = tile->width;
	counted.height = tile->height;
	canvases = 1;
	if (pattern.columns * pattern.rows > 1)
		canvases = 2;
	allowed = svg_layers_allowed(&counted, canvases);
	if (!allowed)
		return 0;

	/* The tile, drawn, and kept when it may be painted from again. */
	error = svg_pattern_draw(canvas, &pattern, tile);
	if (error != 0)
		return error;
	if (keep)
		svg_tile_keep(run, &key, tile);

	/* Succeeded: the shape is painted from the tile. */
	*server = SVG_SERVER_PATTERN;
	return 0;
}

/* Takes what a tile of one period of a pattern follows from. */
static void
svg_tile_key_of(
	struct svg_tile_key *key,
	const struct svg_pattern *pattern,
	float scale_x,
	float scale_y)
{
	/* Every byte set, as the keys are compared whole. */
	memset(key, 0, sizeof(*key));
	key->pattern = pattern->named;
	key->x = pattern->x;
	key->y = pattern->y;
	key->width = pattern->width;
	key->height = pattern->height;
	key->scale_x = scale_x;
	key->scale_y = scale_y;
	if (pattern->boxed && !pattern->viewed) {
		key->box_width = pattern->bbox[2];
		key->box_height = pattern->bbox[3];
	}
	key->view_width = svg_view_width;
	key->view_height = svg_view_height;
}

/* Finds the kept tile of a key; NULL when none is. */
static struct svg_kept_tile *
svg_tile_find(
	struct svg_run *run,
	const struct svg_tile_key *key)
{
	struct svg_kept_tile *kept;
	int index;
	int apart;

	/* Each one that holds pixels. */
	for (index = 0; index < SVG_TILES_KEPT; index++) {
		kept = &run->tiles[index];
		if (kept->tile.pixels == NULL)
			continue;
		apart = memcmp(&kept->key, key, sizeof(*key));
		if (!apart)
			return kept;
	}

	/* None has the values. */
	return NULL;
}

/* Keeps a tile just drawn in the place of the oldest one not being painted from; with none free it stays the holder's. */
static void
svg_tile_keep(
	struct svg_run *run,
	const struct svg_tile_key *key,
	struct svg_tile *tile)
{
	struct svg_kept_tile *kept;
	int index;
	int at;

	/* The next place in turn that no paint looks up now. */
	for (index = 0; index < SVG_TILES_KEPT; index++) {
		at = (run->tiles_next + index) % SVG_TILES_KEPT;
		kept = &run->tiles[at];
		if (kept->painting != 0)
			continue;
		free(kept->tile.pixels);
		kept->key = *key;
		kept->tile = *tile;
		tile->kept = kept;
		kept->painting = 1;
		run->tiles_next = (at + 1) % SVG_TILES_KEPT;
		return;
	}
}

/* Lets a tile go after its paint: the pixels of a kept one stay, those of the holder's own are freed. */
static void
svg_tile_release(
	struct svg_tile *tile)
{
	if (tile->kept != NULL)
		tile->kept->painting--;
	else
		free(tile->pixels);
	memset(tile, 0, sizeof(*tile));
}

/* Frees the tiles a picture's drawing kept. */
static void
svg_tiles_free(
	struct svg_run *run)
{
	int index;

	for (index = 0; index < SVG_TILES_KEPT; index++) {
		free(run->tiles[index].tile.pixels);
		run->tiles[index].tile.pixels = NULL;
	}
}

/*
 * Tells whether a definition (a paint server, a clip path, a mask or a
 * filter) is display: none itself, by its own attributes or its computed
 * style where the picture has an engine.  Such a one is not used.
 */
static int
svg_definition_hidden(
	const struct svg_run *run,
	const struct dom_element *named)
{
	const struct css_style *computed;
	struct css_style *scratch;
	struct svg_style probe;
	int hidden;
	int error;

	/* Its attributes and style attribute. */
	memset(&probe, 0, sizeof(probe));
	hidden = 0;
	svg_style_read(named, &probe, &hidden, 0);
	if (hidden || run->css == NULL)
		return hidden;

	/* The page's style of it, in scratch styles of its own (the caller's style may be in the picture's). */
	scratch = malloc(2U * sizeof(*scratch));
	if (scratch == NULL)
		return 0;
	error = svg_css_style(run, (struct dom_element *)named, scratch, &computed);
	if (error == 0 && computed->display == CSS_DISPLAY_NONE)
		hidden = 1;
	free(scratch);

	/* Succeeded: whether it is hidden. */
	return hidden;
}

/* Finds the first element of a template chain that has an SVG element child; NULL when none has. */
static const struct dom_element *
svg_pattern_content(
	const struct dom_element *const *chain,
	unsigned count)
{
	const struct dom_node *child;
	unsigned index;

	/* Each template in turn. */
	for (index = 0; index < count; index++) {
		for (child = chain[index]->node.first_child; child != NULL; child = child->next) {
			if (child->type == DOM_ELEMENT && ((const struct dom_element *)child)->ns == DOM_NS_SVG)
				return chain[index];
		}
	}

	/* None has content. */
	return NULL;
}

/* Finds the pixels of a canvas (left, top, right, bottom) a shape reaches, margin past its points; 0 when there are none. */
static int
svg_shape_device_bounds(
	const struct svg_shape *shape,
	int width,
	int height,
	float margin,
	float bounds[4])
{
	float min_x;
	float min_y;
	float max_x;
	float max_y;
	size_t index;

	/* The extent of the points; one that is not a finite number gives no pixel. */
	min_x = 0.0f;
	min_y = 0.0f;
	max_x = 0.0f;
	max_y = 0.0f;
	for (index = 0; index < shape->count; index++) {
		if (!isfinite(shape->points[index].x) || !isfinite(shape->points[index].y))
			return 0;
		if (index == 0U || shape->points[index].x < min_x)
			min_x = shape->points[index].x;
		if (index == 0U || shape->points[index].x > max_x)
			max_x = shape->points[index].x;
		if (index == 0U || shape->points[index].y < min_y)
			min_y = shape->points[index].y;
		if (index == 0U || shape->points[index].y > max_y)
			max_y = shape->points[index].y;
	}

	/* Widened to whole pixels, so that the tile's pixels line up with them, and kept on the canvas. */
	bounds[0] = fmaxf(floorf(min_x - margin), 0.0f);
	bounds[1] = fmaxf(floorf(min_y - margin), 0.0f);
	bounds[2] = fminf(ceilf(max_x + margin), (float)width);
	bounds[3] = fminf(ceilf(max_y + margin), (float)height);
	return bounds[2] > bounds[0] && bounds[3] > bounds[1];
}

/*
 * Chooses what of one axis of a tile is drawn: the range [low, high] the
 * shape covers when it is narrower than one period that is not small, else
 * one period (which repeats), with a pixel for each scale device pixels.
 */
static void
svg_pattern_axis(
	float low,
	float high,
	float origin,
	float period,
	float scale,
	float *start,
	float *length,
	int *pixels,
	int *repeat)
{
	float count;

	/* The range, or the period (a small one always, as many narrow shapes may share its tile). */
	if (high - low < period && period * scale > SVG_TILE_SMALL) {
		*start = low;
		*length = high - low;
		*repeat = 0;
	} else {
		*start = origin;
		*length = period;
		*repeat = 1;
	}

	/* The pixels it takes, at least one and at most a side's. */
	count = ceilf(*length * scale - 0.001f);
	if (!(count >= 1.0f))
		count = 1.0f;
	if (count > (float)SVG_PATTERN_SIDE)
		count = (float)SVG_PATTERN_SIDE;
	*pixels = (int)count;
}

/* Finds the origins of the periods a tile's axis lies over (one that repeats over its own; a narrower range over one or two); 0 when they are not finite. */
static int
svg_pattern_periods(
	float origin,
	float period,
	float start,
	float length,
	int repeat,
	float origins[2])
{
	/* A repeating axis is its one period. */
	if (repeat) {
		origins[0] = origin;
		return 1;
	}

	/* The period the range starts in, and the next one when the range reaches into it. */
	origins[0] = origin + floorf((start - origin) / period) * period;
	if (!isfinite(origins[0]))
		return 0;
	if (!(origins[0] + period < start + length))
		return 1;
	origins[1] = origins[0] + period;
	return 2;
}

/*
 * Draws a pattern's content into a tile's pixels: on one canvas when the
 * tile lies in one period, else each period on a canvas of its own, copied
 * where that period is.  The content is styled from initial values and the
 * named pattern's own, as a mask's is.
 */
static int
svg_pattern_draw(
	struct svg_canvas *canvas,
	const struct svg_pattern *pattern,
	struct svg_tile *tile)
{
	struct svg_run *run;
	struct svg_canvas whole;
	struct svg_canvas part;
	struct svg_canvas *target;
	float *spare_pixels[SVG_SPARES];
	float *spare_coverage[SVG_SPARES];
	int spare_count;
	float view_width;
	float view_height;
	int use_styled;
	struct svg_style plain;
	struct svg_matrix placed;
	struct svg_matrix moved;
	struct svg_matrix content;
	struct svg_matrix unit;
	int parts;
	int column;
	int row;
	int error;

	/* The canvas of the tile, and one for a period when there are more than one. */
	run = canvas->run;
	parts = pattern->columns * pattern->rows > 1;
	error = svg_tile_canvas(&whole, run, tile->width, tile->height);
	if (error != 0)
		return error;
	memset(&part, 0, sizeof(part));
	if (parts) {
		error = svg_tile_canvas(&part, run, tile->width, tile->height);
		if (error != 0) {
			free(whole.pixels);
			free(whole.coverage);
			return error;
		}
	}

	/* The layers kept for the next one are of the canvas's size, not the tile's: they are set aside. */
	spare_count = run->spare_count;
	memcpy(spare_pixels, run->spare_pixels, sizeof(spare_pixels));
	memcpy(spare_coverage, run->spare_coverage, sizeof(spare_coverage));
	run->spare_count = 0;

	/* The viewport of percentages is the viewBox's where there is one; the content is styled where it stands. */
	view_width = svg_view_width;
	view_height = svg_view_height;
	if (pattern->viewed) {
		svg_view_width = pattern->view_box[2];
		svg_view_height = pattern->view_box[3];
	}
	use_styled = run->use_styled;
	run->use_styled = run->use_count;
	memset(&plain, 0, sizeof(plain));
	plain.fill_opacity = 1.0f;
	plain.opacity = 1.0f;
	plain.rule = SVG_NONZERO;
	plain.stroke_none = 1;
	plain.stroke_width = 1.0f;
	plain.stroke_opacity = 1.0f;
	svg_content_start(run, pattern->named, &plain);
	run->patterns[run->pattern_count++] = pattern->named;

	/* The pattern's space onto the tile's pixels. */
	placed.a = (float)tile->width / tile->across;
	placed.b = 0.0f;
	placed.c = 0.0f;
	placed.d = (float)tile->height / tile->down;
	placed.e = -tile->x * placed.a;
	placed.f = -tile->y * placed.d;

	/* Each period: the content from its corner, in the viewBox's or the box's units. */
	for (row = 0; error == 0 && row < pattern->rows; row++) {
		for (column = 0; error == 0 && column < pattern->columns; column++) {
			target = &whole;
			if (parts) {
				target = &part;
				memset(part.pixels, 0, (size_t)part.width * (size_t)part.height * 4U * sizeof(float));
			}
			unit.a = 1.0f;
			unit.b = 0.0f;
			unit.c = 0.0f;
			unit.d = 1.0f;
			unit.e = pattern->origin_x[column];
			unit.f = pattern->origin_y[row];
			svg_matrix_multiply(&moved, &placed, &unit);
			content = moved;
			if (pattern->viewed) {
				svg_view_box_matrix(pattern->view_box, pattern->width, pattern->height, &pattern->aspect, &unit);
				svg_matrix_multiply(&content, &moved, &unit);
			} else if (pattern->boxed) {
				unit.a = pattern->bbox[2];
				unit.d = pattern->bbox[3];
				unit.e = 0.0f;
				unit.f = 0.0f;
				svg_matrix_multiply(&content, &moved, &unit);
			}
			error = svg_walk(target, &pattern->content->node, &content, &plain, 1);
			if (error == 0 && parts)
				svg_pattern_copy(&whole, &part, pattern, tile, column, row);
		}
	}

	/* Back as the drawing was, the tile's layers let go. */
	run->pattern_count--;
	run->use_styled = use_styled;
	svg_view_width = view_width;
	svg_view_height = view_height;
	while (run->spare_count > 0) {
		run->spare_count--;
		free(run->spare_pixels[run->spare_count]);
		free(run->spare_coverage[run->spare_count]);
	}
	memcpy(run->spare_pixels, spare_pixels, sizeof(spare_pixels));
	memcpy(run->spare_coverage, spare_coverage, sizeof(spare_coverage));
	run->spare_count = spare_count;
	free(part.pixels);
	free(part.coverage);
	free(whole.coverage);
	if (error != 0) {
		free(whole.pixels);
		return error;
	}

	/* Succeeded: the tile has its pixels. */
	tile->pixels = whole.pixels;
	return 0;
}

/* Makes a transparent canvas of a tile's size, drawn on by the CPU. */
static int
svg_tile_canvas(
	struct svg_canvas *canvas,
	struct svg_run *run,
	int width,
	int height)
{
	memset(canvas, 0, sizeof(*canvas));
	canvas->run = run;
	canvas->sink = &svg_sink_cpu;
	canvas->width = width;
	canvas->height = height;
	canvas->top = height;
	canvas->left = width;
	canvas->pixels = calloc((size_t)width * (size_t)height * 4U, sizeof(float));
	canvas->coverage = calloc((size_t)width + 2U, sizeof(float));
	if (canvas->pixels == NULL || canvas->coverage == NULL) {
		free(canvas->pixels);
		free(canvas->coverage);
		return ENOMEM;
	}

	/* Succeeded: an empty canvas. */
	return 0;
}

/* Copies the pixels of a tile that lie in one of its periods from the canvas that period was drawn on. */
static void
svg_pattern_copy(
	struct svg_canvas *whole,
	const struct svg_canvas *part,
	const struct svg_pattern *pattern,
	const struct svg_tile *tile,
	int column,
	int row)
{
	float boundary;
	int split_x;
	int split_y;
	int left;
	int right;
	int top;
	int bottom;
	int line;
	size_t at;

	/* Where the second period starts along each axis (the far edge when there is one). */
	split_x = whole->width;
	if (pattern->columns > 1) {
		boundary = (pattern->origin_x[1] - tile->x) * (float)whole->width / tile->across;
		split_x = (int)fminf(fmaxf(roundf(boundary), 0.0f), (float)whole->width);
	}
	split_y = whole->height;
	if (pattern->rows > 1) {
		boundary = (pattern->origin_y[1] - tile->y) * (float)whole->height / tile->down;
		split_y = (int)fminf(fmaxf(roundf(boundary), 0.0f), (float)whole->height);
	}

	/* This period's rows and columns. */
	left = column == 0 ? 0 : split_x;
	right = column == 0 ? split_x : whole->width;
	top = row == 0 ? 0 : split_y;
	bottom = row == 0 ? split_y : whole->height;
	for (line = top; line < bottom; line++) {
		at = ((size_t)line * (size_t)whole->width + (size_t)left) * 4U;
		memcpy(&whole->pixels[at], &part->pixels[at], (size_t)(right - left) * 4U * sizeof(float));
	}
}

/* Finds the color of a tile at a point of the pattern's space (premultiplied r, g, b, a), blended from the four pixels round it. */
static void
svg_tile_at(
	const struct svg_tile *tile,
	float x,
	float y,
	float out[4])
{
	const float *first_row;
	const float *second_row;
	float share_x;
	float share_y;
	float top;
	float bottom;
	int column;
	int next_column;
	int row;
	int next_row;
	int channel;

	/* The pixels round the point, and how far between them it is. */
	svg_tile_texels((x - tile->x) * (float)tile->width / tile->across - 0.5f, tile->width, tile->repeat_x, &column, &next_column, &share_x);
	svg_tile_texels((y - tile->y) * (float)tile->height / tile->down - 0.5f, tile->height, tile->repeat_y, &row, &next_row, &share_y);
	first_row = &tile->pixels[(size_t)row * (size_t)tile->width * 4U];
	second_row = &tile->pixels[(size_t)next_row * (size_t)tile->width * 4U];
	for (channel = 0; channel < 4; channel++) {
		top = first_row[column * 4 + channel] + (first_row[next_column * 4 + channel] - first_row[column * 4 + channel]) * share_x;
		bottom = second_row[column * 4 + channel] + (second_row[next_column * 4 + channel] - second_row[column * 4 + channel]) * share_x;
		out[channel] = top + (bottom - top) * share_y;
	}
}

/* Finds the two pixels of one axis of a tile round a position, wrapped on an axis that repeats and kept inside else. */
static void
svg_tile_texels(
	float at,
	int size,
	int repeat,
	int *first,
	int *second,
	float *share)
{
	/* The position kept in range while still a float (one that is not a number cannot be turned into an int). */
	if (!isfinite(at))
		at = 0.0f;
	if (repeat) {
		at = fmodf(at, (float)size);
		if (at < 0.0f)
			at += (float)size;
	} else {
		at = fminf(fmaxf(at, 0.0f), (float)(size - 1));
	}

	/* The pixel before it and the one after. */
	*first = (int)floorf(at);
	*share = at - floorf(at);
	if (*first >= size)
		*first = repeat ? 0 : size - 1;
	*second = *first + 1;
	if (*second >= size)
		*second = repeat ? 0 : size - 1;
}

/* Finds the color of a gradient at a point of its own space (straight r, g, b, a). */
static void
svg_gradient_at(
	const struct svg_gradient *gradient,
	float x,
	float y,
	float out[4])
{
	unsigned index;
	unsigned last;
	unsigned channel;
	float t;
	float dx;
	float dy;
	float length;
	float a;
	float b;
	float c;
	float ex;
	float ey;
	float qx;
	float qy;
	float width;
	float fraction;
	int spread;

	spread = gradient->spread;
	if (!gradient->radial) {
		dx = gradient->x2 - gradient->x1;
		dy = gradient->y2 - gradient->y1;
		length = dx * dx + dy * dy;
		if (length <= 1.0e-12f) {
			t = 1.0f;
			spread = 0;
		} else {
			t = ((x - gradient->x1) * dx + (y - gradient->y1) * dy) / length;
		}
	} else {
		/* The circle through the point that is centred between the focus and the centre, at the share t of the way. */
		ex = gradient->cx - gradient->fx;
		ey = gradient->cy - gradient->fy;
		qx = x - gradient->fx;
		qy = y - gradient->fy;
		a = ex * ex + ey * ey - gradient->r * gradient->r;
		b = qx * ex + qy * ey;
		c = qx * qx + qy * qy;
		t = 1.0f;
		spread = gradient->r > 0.0f ? spread : 0;
		if (gradient->r > 0.0f) {
			if (a < -1.0e-9f)
				t = (b - sqrtf(b * b - a * c)) / a;
			else if (a <= 1.0e-9f && b > 0.0f)
				t = c / (2.0f * b);
		}
	}
	if (!(t == t))
		t = 0.0f;
	if (spread == 2) {
		t -= floorf(t);
	} else if (spread == 1) {
		t = fabsf(t);
		t = fmodf(t, 2.0f);
		if (t > 1.0f)
			t = 2.0f - t;
	} else {
		if (t < 0.0f)
			t = 0.0f;
		if (t > 1.0f)
			t = 1.0f;
	}
	if (!(t == t))
		t = 0.0f;

	/* The stops: the first's color before it, the last's after it, a straight blend between. */
	last = gradient->count - 1U;
	if (t <= gradient->offsets[0]) {
		memcpy(out, gradient->colors[0], 4U * sizeof(float));
		return;
	}
	if (t >= gradient->offsets[last]) {
		memcpy(out, gradient->colors[last], 4U * sizeof(float));
		return;
	}
	for (index = 0; index + 1U < last; index++) {
		if (t < gradient->offsets[index + 1U])
			break;
	}
	width = gradient->offsets[index + 1U] - gradient->offsets[index];
	if (!(width > 0.0f)) {
		memcpy(out, gradient->colors[index + 1U], 4U * sizeof(float));
		return;
	}
	fraction = (t - gradient->offsets[index]) / width;
	for (channel = 0; channel < 4U; channel++)
		out[channel] = gradient->colors[index][channel] +
		    (gradient->colors[index + 1U][channel] - gradient->colors[index][channel]) * fraction;
}

/*
 * Finds the first element with an id under a node, in tree order.  Under a document or its outermost element the
 * document's table of ids answers (a page has many pictures that each name elements); elsewhere the tree is walked.
 */
const struct dom_element *
svg_find_id(
	const struct dom_node *node,
	const char *identifier,
	int depth)
{
	const struct dom_node *child;
	const struct dom_element *element;
	const struct dom_element *found;
	struct wb_buffer buffer;
	struct dom_element *first;
	const char *text;
	size_t index;
	int same;
	int error;

	/* Not too deep. */
	if (depth > SVG_DEPTH * 4)
		return NULL;

	/* The table is of ASCII names; the outermost element itself is not under the node, so one it names is walked for. */
	if (depth == 0 && (node->type == DOM_DOCUMENT || (node->parent != NULL && node->parent->type == DOM_DOCUMENT))) {
		index = 0;
		while (identifier[index] != '\0' && ((unsigned char)identifier[index] & 0x80U) == 0U)
			index++;
		if (identifier[index] == '\0') {
			error = dom_document_first_id(node->document, identifier, &first);
			if (error == 0 && (first == NULL || &first->node != node))
				return first;
		}
	}

	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)child;

		/* This element's id. */
		wb_buffer_init(&buffer);
		text = svg_attribute(element, "id", &buffer);
		same = text != NULL && strcmp(text, identifier) == 0;
		wb_buffer_release(&buffer);
		if (same)
			return element;

		/* Its descendants'. */
		found = svg_find_id(child, identifier, depth + 1);
		if (found != NULL)
			return found;
	}
	return NULL;
}

/* Reads a presentation attribute as a length (em and ex of the font size), or the fallback. */
static float
svg_parse_attribute_number(
	const struct dom_element *element,
	const char *name,
	float font_size,
	float fallback)
{
	struct wb_buffer buffer;
	const char *text;
	float value;
	int valid;

	wb_buffer_init(&buffer);
	text = svg_attribute(element, name, &buffer);
	value = fallback;
	if (text != NULL) {
		value = svg_length(text, font_size, &valid);
		if (!valid)
			value = svg_percent_length(text, name, fallback);
	}
	wb_buffer_release(&buffer);
	return value;
}

/* Reads a percentage (then only white space) as the share of the viewport's width, height or (for a radius) normalized diagonal; else the fallback. */
static float
svg_percent_length(
	const char *text,
	const char *name,
	float fallback)
{
	const char *cursor;
	float percent;
	float basis;

	cursor = text;
	if (!svg_lone_number(&cursor, &percent) || *cursor != '%')
		return fallback;
	cursor++;
	while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\f' || *cursor == '\r')
		cursor++;
	if (*cursor != '\0')
		return fallback;
	basis = svg_view_width;
	if (name[0] == 'y' || name[0] == 'h' || strcmp(name, "cy") == 0 || strcmp(name, "ry") == 0)
		basis = svg_view_height;
	else if (strcmp(name, "r") == 0)
		basis = sqrtf((svg_view_width * svg_view_width + svg_view_height * svg_view_height) / 2.0f);
	return percent * basis / 100.0f;
}

/*
 * Finds a length that places an element's shape, in user units: its computed
 * style's, of which the attribute is a part as a presentation attribute, or
 * with no style the attribute's.  A percentage is of the viewport's width,
 * height or (for r) normalized diagonal.  The fallback stands for auto, and
 * for an attribute that is missing or not valid.
 */
static float
svg_geometry_of(
	const struct dom_element *element,
	const struct svg_style *style,
	enum svg_geometry which,
	float fallback)
{
	static const char *const names[SVG_GEOMETRY_COUNT] = { "x", "y", "cx", "cy", "r", "rx", "ry", "width", "height" };
	const struct css_length *length;
	float basis;
	float zoom;
	int relative;

	/* With no style (a picture no engine styles), the attribute is read. */
	zoom = style->geometry_zoom;
	if (!(zoom > 0.0f))
		return svg_parse_attribute_number(element, names[which], style->font_size, fallback);

	/* Only pixels and what is of a whole are lengths; a keyword is auto. */
	length = &style->geometry[which];
	relative = css_length_relative(length);
	if (length->unit != CSS_UNIT_PX && !relative)
		return fallback;

	/* The whole a percentage is of. */
	switch (which) {
	case SVG_GEOMETRY_Y:
	case SVG_GEOMETRY_CY:
	case SVG_GEOMETRY_RY:
	case SVG_GEOMETRY_HEIGHT:
		basis = svg_view_height;
		break;
	case SVG_GEOMETRY_R:
		basis = sqrtf((svg_view_width * svg_view_width + svg_view_height * svg_view_height) / 2.0f);
		break;
	default:
		basis = svg_view_width;
		break;
	}

	/* The engine's lengths are under the zoom; user units are not. */
	return css_length_at(length, basis * zoom) / zoom;
}

/*
 * Reads an element's attribute as UTF-8 text in the buffer (the name is matched
 * ignoring case); NULL when it has none.
 */
static const char *
svg_attribute(
	const struct dom_element *element,
	const char *name,
	struct wb_buffer *buffer)
{
	size_t index;
	int error;

	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].ns != DOM_NS_NONE)
			continue;
		if (!svg_same_name(element->attributes[index].name, name))
			continue;
		error = vm_string_to_utf8(element->attributes[index].value, buffer);
		if (error != 0)
			return NULL;
		return wb_buffer_string(buffer);
	}
	return NULL;
}

/*
 * Reads the text of an element's style declarations as UTF-8 in the buffer
 * (NULL for none): what a policy's refusal or a script's own change of them
 * kept apart from the style attribute, or else the attribute's value.
 */
static const char *
svg_style_text(
	const struct dom_element *element,
	struct wb_buffer *buffer)
{
	const struct vm_string *declarations;
	const char *text;
	int error;

	/* The declarations the element has. */
	declarations = dom_element_style_text(element);
	if (declarations == NULL)
		return NULL;

	/* The string's characters. */
	error = vm_string_to_utf8(declarations, buffer);
	if (error != 0)
		return NULL;

	/* Succeeded: the text. */
	text = wb_buffer_string(buffer);
	return text;
}

/* Compares a string with an ASCII name ignoring case. */
static int
svg_same_name(
	const struct vm_string *string,
	const char *name)
{
	size_t length;
	size_t index;
	uint16_t unit;
	char wanted;

	length = strlen(name);
	if (string->length != length)
		return 0;
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		wanted = name[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (wanted >= 'A' && wanted <= 'Z')
			wanted = (char)(wanted - 'A' + 'a');
		if (unit != (uint16_t)wanted)
			return 0;
	}
	return 1;
}

/* Tells whether an element's local name is the name (ignoring case). */
static int
svg_name_is(
	const struct dom_element *element,
	const char *name)
{
	return svg_same_name(element->local_name, name);
}

/* Skips white space and commas. */
static void
svg_skip(
	const char **cursor)
{
	while (**cursor == ' ' || **cursor == '\t' || **cursor == '\n' || **cursor == '\f' || **cursor == '\r' || **cursor == ',')
		(*cursor)++;
}

/* Reads a number (a sign, digits, a fraction and an exponent) after white space; 0 when there is none. */
static int
svg_number(
	const char **cursor,
	float *value)
{
	const char *start;
	const char *scan;
	const char *digit;
	char *end;
	double parsed;

	svg_skip(cursor);
	start = *cursor;
	scan = start;
	if (*scan == '+' || *scan == '-')
		scan++;
	if (!((*scan >= '0' && *scan <= '9') || (*scan == '.' && scan[1] >= '0' && scan[1] <= '9')))
		return 0;

	/* The longest number: digits, one point with digits after it, an exponent. */
	while (*scan >= '0' && *scan <= '9')
		scan++;
	if (*scan == '.' && scan[1] >= '0' && scan[1] <= '9') {
		scan++;
		while (*scan >= '0' && *scan <= '9')
			scan++;
	}
	if ((*scan == 'e' || *scan == 'E') &&
	    ((scan[1] >= '0' && scan[1] <= '9') || ((scan[1] == '-' || scan[1] == '+') && scan[2] >= '0' && scan[2] <= '9'))) {
		scan += 2;
		while (*scan >= '0' && *scan <= '9')
			scan++;
	}
	parsed = strtod(start, &end);
	if (end == start)
		return 0;

	/* strtod also takes a point with no digit after it (and an exponent after that): the number is then the sign and the digits alone. */
	if (end != scan) {
		parsed = 0.0;
		for (digit = start + (*start == '+' || *start == '-'); digit < scan; digit++)
			parsed = parsed * 10.0 + (*digit - '0');
		if (*start == '-')
			parsed = -parsed;
	}

	/* A number a float cannot hold is not read, as other browsers do not read it. */
	if (!(parsed >= -FLT_MAX && parsed <= FLT_MAX))
		return 0;
	*value = (float)parsed;
	*cursor = scan;
	return 1;
}

/* What a picture's sides are scaled by to be drawn within the bounds of a bitmap (1: they are within them). */
static float
svg_shown_shrink(
	float width,
	float height)
{
	float shrink;

	/* Brings the longer side within the bound of a side. */
	shrink = 1.0f;
	if (width > SVG_SHOWN_SIDE_MAX)
		shrink = SVG_SHOWN_SIDE_MAX / width;
	if (height * shrink > SVG_SHOWN_SIDE_MAX)
		shrink = SVG_SHOWN_SIDE_MAX / height;

	/* Brings the pixels in all within theirs. */
	if (width * shrink * (height * shrink) > SVG_SHOWN_PIXELS_MAX)
		shrink = sqrtf(SVG_SHOWN_PIXELS_MAX / width / height);

	/* Succeeded: the scale both bounds hold at. */
	return shrink;
}

/* A side in whole pixels: 0 for one not above zero or not a number, the largest int for one an int cannot hold. */
static int
svg_side(
	float side)
{
	if (!(side > 0.0f))
		return 0;
	if (side >= (float)INT_MAX)
		return INT_MAX;
	return (int)(side + 0.5f);
}

/* Reads a number that stands alone (not one of a list): white space may come before it, but no comma. */
static int
svg_lone_number(
	const char **cursor,
	float *value)
{
	while (**cursor == ' ' || **cursor == '\t' || **cursor == '\n' || **cursor == '\f' || **cursor == '\r')
		(*cursor)++;
	if (**cursor == ',')
		return 0;
	return svg_number(cursor, value);
}

/* The font size the root's em lengths are of: the page's for an inline svg (else 16), under the root's own font-size. */
static float
svg_root_font_size(
	const struct dom_element *svg,
	const struct page_svg_paint *paint)
{
	struct svg_style probe;
	int hidden;

	memset(&probe, 0, sizeof(probe));
	probe.font_size = paint != NULL && paint->font_size > 0.0f ? paint->font_size : 16.0f;
	probe.font_weight = 400;
	hidden = 0;
	svg_style_read(svg, &probe, &hidden, paint != NULL);
	return probe.font_size;
}

/*
 * Reads a length: a number with an optional unit (as svg_unit_size takes) and
 * then only white space.  A percentage, a unit that needs the root or the
 * viewport, or anything else after the number is invalid.
 */
static float
svg_length(
	const char *text,
	float font_size,
	int *valid)
{
	const char *cursor;
	float value;
	float size;

	cursor = text;
	*valid = 0;
	if (!svg_lone_number(&cursor, &value) || !svg_unit_size(&cursor, font_size, &size))
		return 0.0f;
	while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\f' || *cursor == '\r')
		cursor++;
	if (*cursor != '\0')
		return 0.0f;
	*valid = 1;
	return value * size;
}

/*
 * Reads a length's unit at the cursor and moves past its letters: none, px,
 * in, cm, mm, pt, pc, q, or em and ex of the font size, in either case; the
 * size is in pixels.  0 for a unit that needs the root or the viewport, or
 * other letters.
 */
static int
svg_unit_size(
	const char **cursor,
	float font_size,
	float *size)
{
	static const char names[][3] = { "", "px", "in", "cm", "mm", "pt", "pc", "q", "em", "ex" };
	static const float sizes[] = { 1.0f, 1.0f, 96.0f, 96.0f / 2.54f, 96.0f / 25.4f, 96.0f / 72.0f, 16.0f, 96.0f / 101.6f };
	char name[3];
	size_t length;
	size_t at;
	char letter;

	length = 0;
	while (length < 3U && (letter = (char)(**cursor | 0x20)) >= 'a' && letter <= 'z') {
		name[length++] = letter;
		(*cursor)++;
	}
	if (length > 2U)
		return 0;
	while (length < 3U)
		name[length++] = '\0';
	for (at = 0; at < sizeof(names) / sizeof(names[0]); at++) {
		if (name[0] != names[at][0] || name[1] != names[at][1])
			continue;
		if (at < sizeof(sizes) / sizeof(sizes[0]))
			*size = sizes[at];
		else
			*size = names[at][1] == 'm' ? font_size : font_size * 0.5f;
		return 1;
	}
	return 0;
}

/* Tells whether a character is CSS white space. */
static int
svg_is_space(
	char letter)
{
	/* A space, a tab or the end of a line or page. */
	switch (letter) {
	case ' ':
	case '\t':
	case '\n':
	case '\r':
	case '\f':
		return 1;
	default:
		return 0;
	}
}

/* Tells whether only CSS white space remains before the end of the string. */
static int
svg_at_end(
	const char *cursor)
{
	while (svg_is_space(*cursor))
		cursor++;
	if (*cursor == '\0')
		return 1;

	return 0;
}

/* The length of the value of a style attribute's declaration, without the spaces at its end and the !important (in any case) it may end with. */
static size_t
svg_without_important(
	const char *text,
	size_t length)
{
	static const char word[] = "important";
	size_t index;
	size_t end;
	char letter;

	/* The spaces after it. */
	while (length > 0 && svg_is_space(text[length - 1U]))
		length--;

	/* The word itself, at the end. */
	if (length < sizeof(word))
		return length;
	end = length - (sizeof(word) - 1U);
	for (index = 0; index < sizeof(word) - 1U; index++) {
		letter = text[end + index];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		if (letter != word[index])
			return length;
	}

	/* The mark, which spaces may part from the word. */
	while (end > 0 && svg_is_space(text[end - 1U]))
		end--;
	if (end == 0 || text[end - 1U] != '!')
		return length;
	end--;

	/* The spaces before the mark. */
	while (end > 0 && svg_is_space(text[end - 1U]))
		end--;

	/* Succeeded: the value alone. */
	return end;
}

/* Parses an SVG paint color through the CSS color parser, handling none and currentColor. */
static int
svg_parse_color(
	const char *text,
	uint32_t *color,
	int *none,
	int *current)
{
	struct wb_units units;
	const char *cursor;
	size_t length;
	uint32_t parsed;
	int is_current;
	int error;

	*none = 0;
	*current = 0;
	cursor = text;

	/* Skips leading ASCII whitespace. */
	while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\r' || *cursor == '\f')
		cursor++;

	/* Stops at a semicolon so inline style slices pass a single declaration value. */
	length = 0;
	while (cursor[length] != '\0' && cursor[length] != ';')
		length++;

	/* Trims trailing ASCII whitespace. */
	while (length > 0 && (cursor[length - 1U] == ' ' || cursor[length - 1U] == '\t' ||
	       cursor[length - 1U] == '\n' || cursor[length - 1U] == '\r' || cursor[length - 1U] == '\f'))
		length--;
	if (length == 0)
		return 0;

	/* Recognizes the SVG paint keyword none (case-insensitive). */
	if (length == 4U &&
	    (cursor[0] == 'n' || cursor[0] == 'N') &&
	    (cursor[1] == 'o' || cursor[1] == 'O') &&
	    (cursor[2] == 'n' || cursor[2] == 'N') &&
	    (cursor[3] == 'e' || cursor[3] == 'E')) {
		*none = 1;
		return 1;
	}

	/* Converts the UTF-8 color slice to UTF-16 units for the CSS color parser. */
	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)cursor, length, &units);
	if (error != 0) {
		wb_units_release(&units);
		return 0;
	}

	/* Parses any CSS color value (named, hex, rgb, hsl, hwb, lab, color(), currentcolor). */
	parsed = 0;
	is_current = 0;
	error = css_canvas_color(units.data, units.length, &parsed, &is_current);
	wb_units_release(&units);
	if (error != 0)
		return 0;

	/* Propagates currentcolor without overwriting the caller's color value. */
	if (is_current) {
		*current = 1;
		return 1;
	}

	/* Succeeded: parsed a concrete CSS color. */
	*color = parsed;
	return 1;
}

/*
 * Keeps the id a paint server reference names: the text after the first # up to a
 * parenthesis, a quote or a space.  A reference without an id, or to another
 * document, is kept as a single space, which names no element, so that what it
 * paints is nothing.
 */
static void
svg_ref_copy(
	char *out,
	struct dom_document *document,
	const char *text)
{
	const char *hash;
	size_t length;
	int named;

	out[0] = ' ';
	out[1] = '\0';
	if (strncmp(text, "url(", 4) == 0)
		text += 4;
	while (*text == ' ')
		text++;
	if (*text == '\'' || *text == '"')
		text++;
	hash = strchr(text, '#');
	if (hash == NULL || memchr(text, ')', (size_t)(hash - text)) != NULL || !page_reference_local(document, text, (size_t)(hash - text)))
		return;
	/* The id after the '#', its CSS and percent escapes decoded; one that does not fit names nothing. */
	text = hash + 1;
	length = svg_ref_end(text);
	named = svg_ref_decode(out, SVG_REF_MAX, text, length, 1);
	if (!named) {
		out[0] = ' ';
		out[1] = '\0';
	}
}

/*
 * Reports how many bytes of a url()'s text after its '#' name the element: to
 * the ')' , a quote or a space that no backslash escapes.
 */
static size_t
svg_ref_end(
	const char *text)
{
	size_t length;

	/* Each byte, a backslash taking the one after it with it. */
	length = 0;
	while (text[length] != '\0' && text[length] != ')' && text[length] != '\'' && text[length] != '"' && text[length] != ' ') {
		if (text[length] == '\\' && text[length + 1U] != '\0')
			length++;
		length++;
	}
	return length;
}

/*
 * Writes the name a fragment's bytes give into out: CSS escapes decoded first
 * when css (a url() as it was written; a computed style's is decoded already),
 * then percent escapes.  Reports 0 for a name that is empty, holds a NUL or
 * does not fit in capacity (so it never names another element by its start),
 * and when memory runs out.
 */
static int
svg_ref_decode(
	char *out,
	size_t capacity,
	const char *text,
	size_t length,
	int css)
{
	struct wb_buffer unescaped;
	struct wb_buffer decoded;
	unsigned char bytes[4];
	uint32_t code;
	size_t index;
	size_t count;
	int digit;
	int fits;
	int error;

	/* The CSS escapes: up to six hex digits and one space after them name a character, any other byte stands for itself. */
	wb_buffer_init(&unescaped);
	wb_buffer_init(&decoded);
	error = 0;
	index = 0;
	while (error == 0 && index < length) {
		if (!css || text[index] != '\\' || index + 1U >= length) {
			error = wb_buffer_append(&unescaped, text + index, 1U);
			index++;
			continue;
		}
		index++;
		code = 0;
		for (count = 0; count < 6U && index < length; count++) {
			digit = svg_hex_digit(text[index]);
			if (digit < 0)
				break;
			code = code * 16U + (uint32_t)digit;
			index++;
		}

		/* No digits: the byte itself. */
		if (count == 0) {
			error = wb_buffer_append(&unescaped, text + index, 1U);
			index++;
			continue;
		}

		/* One white space after the digits ends them. */
		if (index < length && (text[index] == ' ' || text[index] == '\t' || text[index] == '\n'))
			index++;
		if (code == 0 || (code >= 0xd800U && code <= 0xdfffU) || code > 0x10ffffU)
			code = 0xfffdU;
		count = wb_utf8_encode(code, bytes);
		error = wb_buffer_append(&unescaped, (const char *)bytes, count);
	}

	/* The percent escapes. */
	if (error == 0 && unescaped.length != 0)
		error = net_percent_decode(wb_buffer_string(&unescaped), unescaped.length, &decoded);

	/* One that is whole and fits is the name. */
	fits = 0;
	if (error == 0 && decoded.length != 0 && decoded.length < capacity &&
	    memchr(decoded.data, '\0', decoded.length) == NULL) {
		memcpy(out, decoded.data, decoded.length);
		out[decoded.length] = '\0';
		fits = 1;
	}
	wb_buffer_release(&unescaped);
	wb_buffer_release(&decoded);

	/* Succeeded: whether there is a name. */
	return fits;
}

/* Reports a hexadecimal digit's value, or -1 for another byte. */
static int
svg_hex_digit(
	char byte)
{
	/* The three runs of digits. */
	if (byte >= '0' && byte <= '9')
		return byte - '0';
	if (byte >= 'a' && byte <= 'f')
		return byte - 'a' + 10;
	if (byte >= 'A' && byte <= 'F')
		return byte - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Finds the element an href's fragment names, its percent escapes decoded; NULL for none. */
static const struct dom_element *
svg_find_fragment(
	const struct dom_node *node,
	const char *fragment)
{
	const struct dom_element *found;
	struct wb_buffer decoded;
	const char *escape;
	int error;

	/* A fragment with no escape names itself. */
	escape = strchr(fragment, '%');
	if (escape == NULL)
		return svg_find_id(node, fragment, 0);

	/* Looks up the decoded name. */
	wb_buffer_init(&decoded);
	error = net_percent_decode(fragment, strlen(fragment), &decoded);
	found = NULL;
	if (error == 0)
		found = svg_find_id(node, wb_buffer_string(&decoded), 0);
	wb_buffer_release(&decoded);

	/* Succeeded: the element, or NULL. */
	return found;
}

/* Keeps the id a computed style's paint server reference (an atom of the url as written) names: the text after its last #, percent escapes decoded; a reference that has none, does not fit or is to another document is kept as a space. */
void
svg_ref_from_atom(
	char *out,
	struct dom_document *document,
	const struct vm_string *url)
{
	struct wb_buffer whole;
	const char *text;
	const char *mark;
	int error;
	int local;
	int named;

	/* The url as UTF-8 text; one with no fragment names nothing. */
	out[0] = ' ';
	out[1] = '\0';
	wb_buffer_init(&whole);
	error = vm_string_to_utf8(url, &whole);
	mark = NULL;
	if (error == 0 && whole.length != 0) {
		text = wb_buffer_string(&whole);
		mark = strrchr(text, '#');
	}
	if (mark == NULL) {
		wb_buffer_release(&whole);
		return;
	}

	/* The text before the fragment names the document itself, or another. */
	local = 1;
	if (mark != text)
		local = page_reference_local(document, text, (size_t)(mark - text));

	/* The id, its percent escapes decoded (the tokenizer decoded the CSS ones). */
	named = 0;
	if (local)
		named = svg_ref_decode(out, SVG_REF_MAX, mark + 1, strlen(mark + 1), 0);
	if (!named) {
		out[0] = ' ';
		out[1] = '\0';
	}
	wb_buffer_release(&whole);
}

/* Applies one presentation property to a style. */
static void
svg_style_apply(
	struct svg_style *style,
	struct dom_document *document,
	const char *name,
	const char *value)
{
	uint32_t color;
	float number;
	float size;
	const char *cursor;
	int current;
	int none;

	if (strcmp(name, "fill") == 0) {
		if (strncmp(value, "url(", 4) == 0) {
			style->fill_none = 0;
			style->fill_current = 0;
			svg_ref_copy(style->fill_ref, document, value);
			style->fill_fallback = svg_paint_fallback(value, &style->fill, &style->fill_current);
		} else if (svg_parse_color(value, &color, &none, &current)) {
			style->fill_ref[0] = '\0';
			style->fill_none = none;
			style->fill_current = current;
			if (!none && !current)
				style->fill = color;
		}
	} else if (strcmp(name, "fill-opacity") == 0 || strcmp(name, "opacity") == 0) {
		cursor = value;
		if (svg_lone_number(&cursor, &number)) {
			if (*cursor == '%') {
				number /= 100.0f;
				cursor++;
			}
			if (svg_at_end(cursor)) {
				if (number < 0.0f)
					number = 0.0f;
				if (number > 1.0f)
					number = 1.0f;
				if (name[0] == 'o')
					style->opacity = number;
				else
					style->fill_opacity = number;
			}
		}
	} else if (strcmp(name, "stroke") == 0) {
		if (strncmp(value, "url(", 4) == 0) {
			style->stroke_none = 0;
			style->stroke_current = 0;
			svg_ref_copy(style->stroke_ref, document, value);
			style->stroke_fallback = svg_paint_fallback(value, &style->stroke, &style->stroke_current);
		} else if (svg_parse_color(value, &color, &none, &current)) {
			style->stroke_ref[0] = '\0';
			style->stroke_none = none;
			style->stroke_current = current;
			if (!none && !current)
				style->stroke = color;
		}
	} else if (strcmp(name, "stroke-width") == 0) {
		cursor = value;
		if (svg_lone_number(&cursor, &number) && number >= 0.0f) {
			/* A percentage is of the viewport's normalized diagonal. */
			if (*cursor == '%') {
				cursor++;
				size = sqrtf((svg_view_width * svg_view_width + svg_view_height * svg_view_height) / 2.0f) / 100.0f;
			} else if (!svg_unit_size(&cursor, style->font_size, &size)) {
				size = -1.0f;
			}
			if (size >= 0.0f && svg_at_end(cursor))
				style->stroke_width = number * size;
		}
	} else if (strcmp(name, "stroke-opacity") == 0) {
		cursor = value;
		if (svg_lone_number(&cursor, &number)) {
			if (*cursor == '%') {
				number /= 100.0f;
				cursor++;
			}
			if (svg_at_end(cursor)) {
				if (number < 0.0f)
					number = 0.0f;
				if (number > 1.0f)
					number = 1.0f;
				style->stroke_opacity = number;
			}
		}
	} else if (strcmp(name, "stroke-linecap") == 0) {
		if (strncmp(value, "round", 5) == 0)
			style->stroke_cap = 1;
		else if (strncmp(value, "square", 6) == 0)
			style->stroke_cap = 2;
		else if (strncmp(value, "butt", 4) == 0)
			style->stroke_cap = 0;
	} else if (strcmp(name, "stroke-linejoin") == 0) {
		/* miter-clip and arcs are drawn as miter. */
		if (strncmp(value, "miter", 5) == 0 || strncmp(value, "arcs", 4) == 0)
			style->stroke_join = 0;
		else if (strncmp(value, "round", 5) == 0)
			style->stroke_join = 1;
		else if (strncmp(value, "bevel", 5) == 0)
			style->stroke_join = 2;
	} else if (strcmp(name, "stroke-miterlimit") == 0) {
		cursor = value;
		if (svg_lone_number(&cursor, &number) && number >= 0.0f && svg_at_end(cursor))
			style->stroke_miterlimit = number;
	} else if (strcmp(name, "stroke-dasharray") == 0) {
		svg_dashes_parse(style, value);
	} else if (strcmp(name, "stroke-dashoffset") == 0) {
		cursor = value;
		if (svg_dash_length(style, &cursor, &number) && svg_at_end(cursor))
			style->dash_offset = number;
	} else if (strcmp(name, "color") == 0) {
		if (svg_parse_color(value, &color, &none, &current) && !none && !current)
			style->color = color;
	} else if (strcmp(name, "fill-rule") == 0) {
		if (strncmp(value, "evenodd", 7) == 0)
			style->rule = SVG_EVENODD;
		else if (strncmp(value, "nonzero", 7) == 0)
			style->rule = SVG_NONZERO;
	} else if (strcmp(name, "clip-rule") == 0) {
		if (strncmp(value, "evenodd", 7) == 0)
			style->clip_rule = SVG_EVENODD;
		else if (strncmp(value, "nonzero", 7) == 0)
			style->clip_rule = SVG_NONZERO;
	} else if (strcmp(name, "font-size") == 0) {
		cursor = value;
		if (svg_lone_number(&cursor, &number) && number >= 0.0f) {
			if (*cursor == '%') {
				cursor++;
				size = style->font_size / 100.0f;
			} else if (!svg_unit_size(&cursor, style->font_size, &size)) {
				size = -1.0f;
			}
			if (size >= 0.0f && svg_at_end(cursor))
				style->font_size = number * size;
		}
	} else if (strcmp(name, "font-weight") == 0) {
		cursor = value;
		while (svg_is_space(*cursor))
			cursor++;
		if (strncmp(cursor, "bolder", 6) == 0 && svg_at_end(cursor + 6)) {
			if (style->font_weight < 350)
				style->font_weight = 400;
			else if (style->font_weight < 550)
				style->font_weight = 700;
			else if (style->font_weight < 750)
				style->font_weight = 900;
		} else if (strncmp(cursor, "bold", 4) == 0 && svg_at_end(cursor + 4)) {
			style->font_weight = 700;
		} else if (strncmp(cursor, "normal", 6) == 0 && svg_at_end(cursor + 6)) {
			style->font_weight = 400;
		} else if (strncmp(cursor, "lighter", 7) == 0 && svg_at_end(cursor + 7)) {
			if (style->font_weight < 100)
				;
			else if (style->font_weight < 550)
				style->font_weight = 100;
			else if (style->font_weight < 750)
				style->font_weight = 400;
			else
				style->font_weight = 700;
		} else if (svg_lone_number(&cursor, &number) && number >= 1.0f && number <= 1000.0f && svg_at_end(cursor)) {
			style->font_weight = (int)number;
		}
	} else if (strcmp(name, "font-family") == 0) {
		svg_family_parse(value, &style->monospace);
	} else if (strcmp(name, "text-anchor") == 0) {
		if (strncmp(value, "middle", 6) == 0)
			style->anchor = 1;
		else if (strncmp(value, "end", 3) == 0)
			style->anchor = 2;
		else if (strncmp(value, "start", 5) == 0)
			style->anchor = 0;
	} else if (strcmp(name, "dominant-baseline") == 0 || strcmp(name, "alignment-baseline") == 0) {
		svg_baseline_parse(value, name[0] == 'a', name[0] == 'a' ? &style->align : &style->baseline);
	} else if (strcmp(name, "visibility") == 0) {
		if (strncmp(value, "visible", 7) == 0)
			style->invisible = 0;
		else if (strncmp(value, "hidden", 6) == 0 || strncmp(value, "collapse", 8) == 0)
			style->invisible = 1;
	} else if (strcmp(name, "marker-start") == 0 || strcmp(name, "marker-mid") == 0 ||
	    strcmp(name, "marker-end") == 0 || strcmp(name, "marker") == 0) {
		char ref[SVG_REF_MAX];

		ref[0] = '\0';
		if (strncmp(value, "url(", 4) == 0)
			svg_ref_copy(ref, document, value);
		else if (strcmp(value, "none") != 0)
			return;
		if (strcmp(name, "marker-start") == 0 || strcmp(name, "marker") == 0)
			memcpy(style->marker_start, ref, sizeof(ref));
		if (strcmp(name, "marker-mid") == 0 || strcmp(name, "marker") == 0)
			memcpy(style->marker_mid, ref, sizeof(ref));
		if (strcmp(name, "marker-end") == 0 || strcmp(name, "marker") == 0)
			memcpy(style->marker_end, ref, sizeof(ref));
	}
}

/*
 * Gives an element of a clip path's content the paints of its bare geometry:
 * the clip is the area of its fill, whatever its fill, stroke and opacity
 * are (CSS Masking 1 "The clipPath element"), so that a shape with fill="none"
 * clips as a painted one does.  Whether it is displayed and visible still
 * counts.  An element elsewhere, a mask's content too, keeps its paints.
 */
static void
svg_style_clip(
	const struct svg_run *run,
	struct svg_style *style)
{
	/* Leaves what is not drawn for a clip path as it is. */
	if (run->clip_count <= run->mask_count)
		return;

	/* The whole area of the fill, opaque, and no stroke around it. */
	style->fill = 0xffffffffU;
	style->fill_none = 0;
	style->fill_current = 0;
	style->fill_ref[0] = '\0';
	style->fill_opacity = 1.0f;
	style->opacity = 1.0f;
	style->rule = style->clip_rule;
	style->stroke_none = 1;
}

/* Reads one length of a dash pattern: a number with a unit, or a percentage (of the viewport's normalized diagonal); 0 when there is none. */
static int
svg_dash_length(
	const struct svg_style *style,
	const char **cursor,
	float *length)
{
	float number;
	float size;
	int parsed;

	/* Reads the number without accepting a leading comma. */
	parsed = svg_lone_number(cursor, &number);
	if (!parsed)
		return 0;

	/* Reads the size of its unit, a hundredth of the diagonal for a percentage. */
	if (**cursor == '%') {
		(*cursor)++;
		size = sqrtf((svg_view_width * svg_view_width + svg_view_height * svg_view_height) / 2.0f) / 100.0f;
	} else {
		parsed = svg_unit_size(cursor, style->font_size, &size);
		if (!parsed)
			return 0;
	}

	/* Refuses a length a float does not hold. */
	number *= size;
	if (!isfinite(number))
		return 0;

	/* Succeeded: the length in user units. */
	*length = number;
	return 1;
}

/* Takes a stroke-dasharray: none, or lengths separated by commas and spaces.  One that does not parse, or has a negative length, changes nothing. */
static void
svg_dashes_parse(
	struct svg_style *style,
	const char *value)
{
	float dashes[SVG_DASHES_MAX];
	const char *cursor;
	float length;
	unsigned count;
	int differs;
	int parsed;

	/* Takes the keywords of a solid stroke (the initial value is none). */
	cursor = value;
	while (svg_is_space(*cursor))
		cursor++;
	differs = 1;
	if (strncmp(cursor, "none", 4) == 0 && svg_at_end(cursor + 4))
		differs = 0;
	else if (strncmp(cursor, "initial", 7) == 0 && svg_at_end(cursor + 7))
		differs = 0;
	if (differs == 0) {
		style->dash_count = 0;
		return;
	}

	/* Reads the lengths, separated by white space or a single comma. */
	count = 0;
	while (*cursor != '\0') {
		parsed = svg_dash_length(style, &cursor, &length);
		if (!parsed)
			return;

		/* Refuses the whole list for a negative length. */
		if (length < 0.0f)
			return;

		/* Keeps the length, but for the ones past the most kept. */
		if (count < SVG_DASHES_MAX) {
			dashes[count] = length;
			count++;
		}

		while (svg_is_space(*cursor))
			cursor++;
		if (*cursor == '\0')
			break;
		if (*cursor == ',') {
			cursor++;
			while (svg_is_space(*cursor))
				cursor++;
			if (*cursor == '\0')
				return;
		}
	}

	/* Leaves the dashes there were for an empty list. */
	if (count == 0U)
		return;

	/* Puts the list in the style. */
	memcpy(style->dashes, dashes, count * sizeof(dashes[0]));
	style->dash_count = count;
}

/*
 * Reads a font-family list into whether its text is drawn with the monospace
 * face: the first family the system has a face for decides, as in a canvas's
 * font.  inherit, a value that is not a list, and one without memory to read
 * it leave it.
 */
static void
svg_family_parse(
	const char *value,
	int *monospace)
{
	/* The size and the line height the list follows in a font shorthand. */
	static const char size[] = "16px/1 ";
	struct css_canvas_font font;
	struct wb_units units;
	size_t index;
	char quote;
	int error;

	/* The size, then the list, without the !important a declaration may end with (a mark in quotes is a name's). */
	wb_units_init(&units);
	error = 0;
	for (index = 0; size[index] != '\0' && error == 0; index++)
		error = wb_units_append_code_point(&units, (unsigned char)size[index]);
	quote = '\0';
	for (; *value != '\0' && error == 0; value++) {
		if (quote == '\0' && *value == '!')
			break;
		if (quote == '\0' && (*value == '"' || *value == '\''))
			quote = *value;
		else if (*value == quote)
			quote = '\0';
		error = wb_units_append_code_point(&units, (unsigned char)*value);
	}

	/* The first family the system has a face for decides; the words that take the parent's leave it. */
	if (error == 0)
		error = css_canvas_font(units.data, units.length, 16.0f, 16.0f, &font);
	wb_units_release(&units);
	if (error != 0)
		return;
	if (font.family_count == 1U && (svg_word_is(font.family[0], font.family_length[0], "inherit") ||
	    svg_word_is(font.family[0], font.family_length[0], "unset")))
		return;
	*monospace = font.monospace;
}

/* Tells whether UTF-16 units are an ASCII word given in small letters, in any ASCII case. */
static int
svg_word_is(
	const uint16_t *units,
	size_t length,
	const char *word)
{
	uint16_t unit;
	size_t index;

	if (strlen(word) != length)
		return 0;
	for (index = 0; index < length; index++) {
		unit = units[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (unsigned char)word[index])
			return 0;
	}
	return 1;
}

/*
 * Reads a dominant-baseline or alignment-baseline keyword into a baseline;
 * one not known leaves it.  auto (and baseline for alignment-baseline) is
 * SVG_BASELINE_AUTO; before-edge and after-edge are alignment-baseline's only.
 */
static void
svg_baseline_parse(
	const char *value,
	int alignment,
	enum svg_baseline *baseline)
{
	if (strcmp(value, "auto") == 0 || (alignment && strcmp(value, "baseline") == 0))
		*baseline = SVG_BASELINE_AUTO;
	else if (strcmp(value, "alphabetic") == 0 || (!alignment && strcmp(value, "use-script") == 0))
		*baseline = SVG_BASELINE_ALPHABETIC;
	else if (strcmp(value, "middle") == 0)
		*baseline = SVG_BASELINE_MIDDLE;
	else if (strcmp(value, "central") == 0)
		*baseline = SVG_BASELINE_CENTRAL;
	else if (strcmp(value, "hanging") == 0)
		*baseline = SVG_BASELINE_HANGING;
	else if (strcmp(value, "mathematical") == 0)
		*baseline = SVG_BASELINE_MATHEMATICAL;
	else if (strcmp(value, "ideographic") == 0)
		*baseline = SVG_BASELINE_IDEOGRAPHIC;
	else if (strcmp(value, "text-before-edge") == 0 || (alignment && strcmp(value, "before-edge") == 0))
		*baseline = SVG_BASELINE_TOP;
	else if (strcmp(value, "text-after-edge") == 0 || (alignment && strcmp(value, "after-edge") == 0))
		*baseline = SVG_BASELINE_BOTTOM;
}

/* Whether a property of the root element is one the page's CSS has already settled. */
static int
svg_root_skips(
	const char *name)
{
	return strcmp(name, "fill") == 0 || strcmp(name, "stroke") == 0 || strcmp(name, "color") == 0 ||
	    strcmp(name, "opacity") == 0;
}

/*
 * Reads an element's presentation attributes and its style attribute into a style; hidden when it is not drawn.
 * The root element's fill, stroke, color, opacity and display are the page's CSS's, so root skips them.
 */
static void
svg_style_read(
	const struct dom_element *element,
	struct svg_style *style,
	int *hidden,
	int root)
{
	struct wb_buffer buffer;
	char declarations[1024];
	char name[32];
	char value[sizeof(declarations)];
	const char *text;
	const char *cursor;
	size_t index;
	size_t length;
	size_t count;
	size_t stripped;
	int phase;
	int pass;
	int important;
	int font_size;
	int skipped;
	int match;
	int is_space;

	/* alignment-baseline is the element's own, not inherited. */
	style->align = SVG_BASELINE_AUTO;

	/* The language is inherited unless the element declares its own. */
	svg_style_language(element, style);

	/* The attributes. */
	for (index = 0; index < sizeof(svg_fast_style_names) / sizeof(svg_fast_style_names[0]); index++) {
		if (root && svg_root_skips(svg_fast_style_names[index]))
			continue;
		wb_buffer_init(&buffer);
		text = svg_attribute(element, svg_fast_style_names[index], &buffer);
		if (text != NULL)
			svg_style_apply(style, element->node.document, svg_fast_style_names[index], text);
		wb_buffer_release(&buffer);
	}

	/* display (visibility is read with the others). */
	wb_buffer_init(&buffer);
	text = svg_attribute(element, "display", &buffer);
	if (!root && text != NULL && strncmp(text, "none", 4) == 0)
		*hidden = 1;
	wb_buffer_release(&buffer);

	/* The style attribute's declarations override. */
	wb_buffer_init(&buffer);
	text = svg_style_text(element, &buffer);
	if (text == NULL) {
		wb_buffer_release(&buffer);
		return;
	}
	length = strlen(text);
	if (length >= sizeof(declarations))
		length = sizeof(declarations) - 1U;
	memcpy(declarations, text, length);
	declarations[length] = '\0';
	wb_buffer_release(&buffer);

	/* Resolves winning font-size before other properties so em lengths use it; each phase applies normal declarations before !important ones. */
	for (phase = 0; phase < 2; phase++) {
		/* Applies normal declarations on pass 0 and !important declarations on pass 1. */
		for (pass = 0; pass < 2; pass++) {
			/* Scans each declaration in the style attribute in source order. */
			cursor = declarations;
			while (*cursor != '\0') {
				/* Skips leading whitespace and empty declarations. */
				while (*cursor == ' ' || *cursor == ';')
					cursor++;
				count = 0;
				while (*cursor != '\0' && *cursor != ':' && *cursor != ';') {
					if (count < sizeof(name) - 1U) {
						name[count] = *cursor;
						count++;
					}
					cursor++;
				}
				name[count] = '\0';
				while (count > 0U && name[count - 1U] == ' ') {
					count--;
					name[count] = '\0';
				}
				if (*cursor != ':')
					break;
				cursor++;
				while (*cursor == ' ')
					cursor++;
				count = 0;
				while (*cursor != '\0' && *cursor != ';') {
					if (count < sizeof(value) - 1U) {
						value[count] = *cursor;
						count++;
					}
					cursor++;
				}

				/* Trims trailing whitespace before testing whether !important is present. */
				while (count > 0U) {
					is_space = svg_is_space(value[count - 1U]);
					if (!is_space)
						break;
					count--;
				}
				stripped = svg_without_important(value, count);
				important = 0;
				if (stripped != count)
					important = 1;
				if (important != pass)
					continue;
				value[stripped] = '\0';

				/* Restricts phase 0 to font-size and phase 1 to all other properties. */
				match = strcmp(name, "font-size");
				font_size = 0;
				if (match == 0)
					font_size = 1;
				if (phase == 0 && !font_size)
					continue;
				if (phase == 1 && font_size)
					continue;

				/* Skips root properties already governed by the page's CSS. */
				skipped = 0;
				if (root) {
					if (font_size)
						skipped = 1;
					if (!skipped) {
						match = svg_root_skips(name);
						if (match != 0)
							skipped = 1;
					}
					if (!skipped) {
						match = strcmp(name, "display");
						if (match == 0)
							skipped = 1;
					}
					if (!skipped) {
						match = strcmp(name, "font-weight");
						if (match == 0)
							skipped = 1;
					}
					if (!skipped) {
						match = strcmp(name, "font-family");
						if (match == 0)
							skipped = 1;
					}
				}
				if (skipped)
					continue;

				/* Updates hidden state for display so later or !important declarations can both hide and unhide. */
				match = strcmp(name, "display");
				if (match == 0) {
					match = strncmp(value, "none", 4);
					is_space = svg_is_space(value[4]);
					if (match == 0 && (value[4] == '\0' || is_space)) {
						*hidden = 1;
					} else if (value[0] != '\0') {
						*hidden = 0;
					}
				}

				/* Applies the declaration to the resolved SVG style. */
				svg_style_apply(style, element->node.document, name, value);
			}
		}
	}
}

/* Reads the element's own language: an XML lang before the lang attribute. */
static void
svg_style_language(
	const struct dom_element *element,
	struct svg_style *style)
{
	const struct dom_attribute *attribute;
	struct vm_string *language;
	size_t index;

	/* An xml:lang takes precedence. */
	language = NULL;
	for (index = 0; index < element->attribute_count && language == NULL; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns == DOM_NS_XML && svg_same_name(attribute->name, "lang"))
			language = attribute->value;
	}

	/* Else the plain lang attribute. */
	if (language == NULL)
		language = dom_attribute_ascii(element, "lang");

	/* A declared language replaces the inherited one. */
	if (language != NULL)
		style->language = css_language_kind(language);
}

/* result = left * right (the right is applied first). */
static void
svg_matrix_multiply(
	struct svg_matrix *result,
	const struct svg_matrix *left,
	const struct svg_matrix *right)
{
	struct svg_matrix product;

	product.a = left->a * right->a + left->c * right->b;
	product.b = left->b * right->a + left->d * right->b;
	product.c = left->a * right->c + left->c * right->d;
	product.d = left->b * right->c + left->d * right->d;
	product.e = left->a * right->e + left->c * right->f + left->e;
	product.f = left->b * right->e + left->d * right->f + left->f;
	*result = product;
}

/* Parses a transform list (matrix, translate, scale, rotate, skewX, skewY); 0 when it has none. */
static int
svg_matrix_parse(
	const char *text,
	struct svg_matrix *matrix)
{
	struct svg_matrix part;
	struct svg_matrix next;
	float values[6];
	float angle;
	const char *cursor;
	char name[16];
	size_t length;
	int count;
	int found;

	matrix->a = 1.0f;
	matrix->b = 0.0f;
	matrix->c = 0.0f;
	matrix->d = 1.0f;
	matrix->e = 0.0f;
	matrix->f = 0.0f;
	found = 0;
	cursor = text;
	for (;;) {
		svg_skip(&cursor);
		length = 0;
		while ((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z')) {
			if (length < sizeof(name) - 1U) {
				name[length] = *cursor;
				length++;
			}
			cursor++;
		}
		name[length] = '\0';
		if (length == 0U || *cursor != '(')
			break;
		cursor++;
		count = 0;
		while (count < 6 && svg_number(&cursor, &values[count]))
			count++;
		svg_skip(&cursor);
		if (*cursor != ')')
			break;
		cursor++;

		/* This function's matrix. */
		part.a = 1.0f;
		part.b = 0.0f;
		part.c = 0.0f;
		part.d = 1.0f;
		part.e = 0.0f;
		part.f = 0.0f;
		if (strcmp(name, "matrix") == 0 && count == 6) {
			part.a = values[0];
			part.b = values[1];
			part.c = values[2];
			part.d = values[3];
			part.e = values[4];
			part.f = values[5];
		} else if (strcmp(name, "translate") == 0 && count >= 1) {
			part.e = values[0];
			part.f = count >= 2 ? values[1] : 0.0f;
		} else if (strcmp(name, "scale") == 0 && count >= 1) {
			part.a = values[0];
			part.d = count >= 2 ? values[1] : values[0];
		} else if (strcmp(name, "rotate") == 0 && count >= 1) {
			angle = values[0] * 3.14159265f / 180.0f;
			part.a = cosf(angle);
			part.b = sinf(angle);
			part.c = -sinf(angle);
			part.d = cosf(angle);
			if (count == 3) {
				part.e = values[1] - part.a * values[1] - part.c * values[2];
				part.f = values[2] - part.b * values[1] - part.d * values[2];
			}
		} else if (strcmp(name, "skewX") == 0 && count >= 1) {
			part.c = tanf(values[0] * 3.14159265f / 180.0f);
		} else if (strcmp(name, "skewY") == 0 && count >= 1) {
			part.b = tanf(values[0] * 3.14159265f / 180.0f);
		} else {
			break;
		}
		svg_matrix_multiply(&next, matrix, &part);
		*matrix = next;
		found = 1;
	}
	return found;
}

/*
 * Finds an element's own transform in user units.  With a computed style it
 * is its transform and individual transform properties about its
 * transform-origin, measured in the svg's viewport or, with another
 * transform-box, in the element's bounding box; without one it is its
 * transform attribute, and so it is for an element whose bounding box is not
 * known.  An element whose display is contents has no transform.  Tells
 * whether it has one.
 */
static int
svg_transform_of(
	const struct dom_element *element,
	const struct css_style *computed,
	float font_size,
	struct svg_matrix *local)
{
	struct css_transform_parts parts;
	struct css_matrix own;
	struct svg_style plain;
	struct wb_buffer buffer;
	const char *text;
	float box[4];
	int hidden;
	int boxed;
	int found;

	/* An element whose display is contents has no box, and so no transform. */
	if (computed != NULL && computed->display == CSS_DISPLAY_CONTENTS)
		return 0;

	/* A style with no function and no individual property has none either (transform: none wins over the attribute), whatever its box. */
	if (computed != NULL && computed->transform_op_count == 0 && computed->transform_own == 0)
		return 0;

	/* The reference box is the viewport, or the element's bounding box for any other transform-box. */
	box[0] = 0.0f;
	box[1] = 0.0f;
	box[2] = svg_view_width;
	box[3] = svg_view_height;
	boxed = 1;
	if (computed != NULL && computed->transform_box != CSS_TRANSFORM_BOX_VIEW) {
		memset(&plain, 0, sizeof(plain));
		plain.font_size = font_size;
		hidden = 0;
		svg_css_apply(&plain, element->node.document, computed, &hidden);
		if (svg_reference_box(NULL, element, &plain, 0, box, &boxed) != 0)
			boxed = 0;
	}

	/* A drawing without the page's style reads the attribute, and so does an element with no bounding box here (for example a text or use without a run). */
	if (computed == NULL || !boxed) {
		wb_buffer_init(&buffer);
		text = svg_attribute(element, "transform", &buffer);
		found = text != NULL && svg_matrix_parse(text, local);
		wb_buffer_release(&buffer);
		return found;
	}

	/* The style's transform, which the attribute is a part of as a presentation attribute, about its origin. */
	css_transform_parts_of(computed, &parts);
	if (!css_transform_parts_matrix(&parts, box, &own))
		return 0;
	local->a = own.a;
	local->b = own.b;
	local->c = own.c;
	local->d = own.d;
	local->e = own.e;
	local->f = own.f;

	/* Succeeded: the element has a transform. */
	return 1;
}

/* Extends a [min_x, min_y, max_x, max_y] accumulator with a rectangle. */
static void
svg_bounds_union(
	float bounds[4],
	int *has,
	const float rect[4])
{
	float x1;
	float y1;

	x1 = rect[0] + rect[2];
	y1 = rect[1] + rect[3];
	if (!*has) {
		bounds[0] = rect[0];
		bounds[1] = rect[1];
		bounds[2] = x1;
		bounds[3] = y1;
		*has = 1;
		return;
	}
	if (rect[0] < bounds[0])
		bounds[0] = rect[0];
	if (rect[1] < bounds[1])
		bounds[1] = rect[1];
	if (x1 > bounds[2])
		bounds[2] = x1;
	if (y1 > bounds[3])
		bounds[3] = y1;
}

/* Transforms a rectangle's four corners by an optional matrix and unions the resulting axis-aligned box into bounds. */
static void
svg_bounds_transform(
	float bounds[4],
	int *has,
	const float rect[4],
	const struct svg_matrix *matrix)
{
	float xs[4];
	float ys[4];
	float min_x;
	float min_y;
	float max_x;
	float max_y;
	float tx;
	float ty;
	float placed[4];
	int index;

	if (matrix == NULL) {
		svg_bounds_union(bounds, has, rect);
		return;
	}
	xs[0] = rect[0];
	ys[0] = rect[1];
	xs[1] = rect[0] + rect[2];
	ys[1] = rect[1];
	xs[2] = rect[0];
	ys[2] = rect[1] + rect[3];
	xs[3] = rect[0] + rect[2];
	ys[3] = rect[1] + rect[3];
	min_x = 0.0f;
	min_y = 0.0f;
	max_x = 0.0f;
	max_y = 0.0f;
	for (index = 0; index < 4; index++) {
		tx = matrix->a * xs[index] + matrix->c * ys[index] + matrix->e;
		ty = matrix->b * xs[index] + matrix->d * ys[index] + matrix->f;
		if (index == 0 || tx < min_x)
			min_x = tx;
		if (index == 0 || tx > max_x)
			max_x = tx;
		if (index == 0 || ty < min_y)
			min_y = ty;
		if (index == 0 || ty > max_y)
			max_y = ty;
	}
	placed[0] = min_x;
	placed[1] = min_y;
	placed[2] = max_x - min_x;
	placed[3] = max_y - min_y;
	svg_bounds_union(bounds, has, placed);
}

/* Expands a shape's user-space bounding box to enclose its solid stroke (caps, joins, and miter limit; dashes ignored). */
static int
svg_shape_stroke_bbox(
	const struct svg_shape *shape,
	const struct svg_style *style,
	float box[4])
{
	struct vec_stroke_style stroke;
	struct vec_lines center;
	struct vec_lines pieces;
	const struct svg_point *from;
	float bounds[4];
	float min_x;
	float min_y;
	float max_x;
	float max_y;
	float x;
	float y;
	unsigned flags;
	size_t index;
	int error;

	vec_lines_init(&center);
	vec_lines_init(&pieces);

	/* Builds user-space polylines from the shape's points. */
	error = 0;
	for (index = 0; index < shape->count && error == 0; index++) {
		from = &shape->points[index];
		flags = from->smooth ? 0U : VEC_VERTEX_CORNER;
		if (index != 0U && !from->begin) {
			error = vec_lines_add(&center, from->x, from->y, flags);
			continue;
		}
		error = vec_lines_begin(&center, from->x, from->y, flags);
		if (error == 0 && from->closed)
			vec_lines_close(&center);
	}

	/* Configures a solid stroke (stroke-dasharray is ignored for stroke-box). */
	memset(&stroke, 0, sizeof(stroke));
	stroke.width = style->stroke_width;
	stroke.cap = VEC_CAP_BUTT;
	if (style->stroke_cap == 1)
		stroke.cap = VEC_CAP_ROUND;
	else if (style->stroke_cap == 2)
		stroke.cap = VEC_CAP_SQUARE;
	stroke.join = VEC_JOIN_MITER;
	if (style->stroke_join == 1)
		stroke.join = VEC_JOIN_ROUND;
	else if (style->stroke_join == 2)
		stroke.join = VEC_JOIN_BEVEL;
	stroke.miter_limit = style->stroke_miterlimit >= 1.0f ? style->stroke_miterlimit : 1.0f;
	stroke.dash_scale = 1.0f;
	stroke.tolerance = VEC_TOLERANCE_DEFAULT;

	/* Generates the stroke pieces in user space. */
	if (error == 0)
		error = vec_stroke(&center, &stroke, NULL, &pieces);
	vec_lines_release(&center);
	if (error == ENOMEM) {
		vec_lines_release(&pieces);
		return ENOMEM;
	}

	/* Unions the stroke vertices with the fill bounding box. */
	if (error == 0 && pieces.vertex_count > 0U) {
		min_x = pieces.vertices[0].x;
		max_x = min_x;
		min_y = pieces.vertices[0].y;
		max_y = min_y;
		for (index = 1U; index < pieces.vertex_count; index++) {
			x = pieces.vertices[index].x;
			y = pieces.vertices[index].y;
			if (x < min_x)
				min_x = x;
			if (x > max_x)
				max_x = x;
			if (y < min_y)
				min_y = y;
			if (y > max_y)
				max_y = y;
		}
		bounds[0] = box[0];
		bounds[1] = box[1];
		bounds[2] = box[0] + box[2];
		bounds[3] = box[1] + box[3];
		if (min_x < bounds[0])
			bounds[0] = min_x;
		if (min_y < bounds[1])
			bounds[1] = min_y;
		if (max_x > bounds[2])
			bounds[2] = max_x;
		if (max_y > bounds[3])
			bounds[3] = max_y;
		box[0] = bounds[0];
		box[1] = bounds[1];
		box[2] = bounds[2] - bounds[0];
		box[3] = bounds[3] - bounds[1];
	}
	vec_lines_release(&pieces);
	return 0;
}

/* Recursively computes the object bounding box (fill or stroke) of an element in its own user space. */
static int
svg_reference_box_walk(
	struct svg_run *run,
	const struct dom_element *element,
	const struct dom_element *use,
	const struct svg_style *style,
	int with_stroke,
	float box[4],
	int *has,
	int depth)
{
	struct svg_shape shape;
	struct svg_matrix identity;
	struct svg_matrix local;
	struct svg_matrix viewport_matrix;
	struct svg_style child_style;
	const struct dom_node *child;
	const struct dom_node *only;
	const struct dom_element *sub;
	const struct dom_element *target;
	const struct css_style *computed;
	struct css_style *copy;
	float bounds[4];
	float child_box[4];
	float inner_box[4];
	float vrect[4];
	float saved_width;
	float saved_height;
	float next_width;
	float next_height;
	float half;
	float pad;
	float x;
	float y;
	int child_has;
	int has_local;
	int hidden;
	int is_viewport;
	int is_container;
	int error;

	/* Nested too deep produces no box. */
	*has = 0;
	if (depth > SVG_DEPTH)
		return 0;

	/* Uses of uses multiply: past the share of a picture the box is not told. */
	if (run != NULL) {
		if (run->box_visits >= SVG_VISITS_MAX) {
			run->box_unknown = 1;
			return 0;
		}
		run->box_visits++;
	}

	/* Nested <svg> and <use>-referenced <svg>/<symbol> establish a viewport whose x, y, and viewBox transform their children. */
	is_viewport = 0;
	if (svg_name_is(element, "symbol")) {
		if (use == NULL && depth == 0 && run != NULL && run->use_count > 0 && run->targets[run->use_count - 1] == element)
			use = run->uses[run->use_count - 1];
		if (use != NULL) {
			is_viewport = 1;
		} else {
			if (run != NULL)
				run->box_unknown = 1;
			return 0;
		}
	} else if (svg_name_is(element, "svg")) {
		if (use == NULL && depth == 0 && run != NULL && run->use_count > 0 && run->targets[run->use_count - 1] == element)
			use = run->uses[run->use_count - 1];
		if (use != NULL) {
			is_viewport = 1;
		} else if (run != NULL) {
			is_viewport = element != run->root;
		} else if (element->node.parent != NULL &&
		    element->node.parent->type == DOM_ELEMENT &&
		    ((const struct dom_element *)element->node.parent)->ns == DOM_NS_SVG) {
			is_viewport = 1;
		}
	}

	/* Container elements union the transformed bounding boxes of their rendered children. */
	is_container = is_viewport || svg_name_is(element, "g") || svg_name_is(element, "a") ||
	    svg_name_is(element, "switch") || svg_name_is(element, "svg");
	if (is_container) {
		saved_width = svg_view_width;
		saved_height = svg_view_height;

		/* Switches the percentage viewport size when entering a nested viewport. */
		if (is_viewport) {
			if (!svg_viewport_transform(element, use, style->font_size, vrect, &viewport_matrix, &next_width, &next_height))
				return 0;
			svg_view_width = next_width;
			svg_view_height = next_height;
		}

		/* Selects the single active child of a <switch>. */
		only = NULL;
		if (svg_name_is(element, "switch")) {
			only = svg_switch_choice(&element->node);
			if (only == NULL) {
				svg_view_width = saved_width;
				svg_view_height = saved_height;
				return 0;
			}
		}

		/* Walks rendered SVG children and unions each child's transformed box. */
		bounds[0] = 0.0f;
		bounds[1] = 0.0f;
		bounds[2] = 0.0f;
		bounds[3] = 0.0f;
		copy = NULL;
		error = 0;
		for (child = element->node.first_child; child != NULL; child = child->next) {
			if (child->type != DOM_ELEMENT)
				continue;
			if (only != NULL && child != only)
				continue;
			sub = (const struct dom_element *)child;
			if (sub->ns != DOM_NS_SVG)
				continue;
			if (svg_never_drawn(sub) && !svg_name_is(sub, "foreignObject"))
				continue;

			/* Stops early when the box is already unknown or visit/use limits are reached. */
			if (run != NULL) {
				if (run->box_unknown)
					break;
				if (run->box_visits >= SVG_VISITS_MAX) {
					run->box_unknown = 1;
					break;
				}
				if (run->use_count >= SVG_USE_DEPTH && svg_name_is(sub, "use"))
					continue;
			}

			/* Resolves the child's inherited style and local transform before recursing. */
			child_style = *style;
			child_style.opacity = 1.0f;
			child_style.geometry_zoom = 0.0f;
			hidden = 0;
			svg_style_read(sub, &child_style, &hidden, 0);
			computed = run != NULL ? svg_css_of(run, sub, style->css, &copy, &child_style.css) : NULL;
			if (computed != NULL)
				svg_css_apply(&child_style, sub->node.document, computed, &hidden);
			if (hidden)
				continue;
			has_local = svg_transform_of(sub, computed, child_style.font_size, &local);
			child_has = 0;
			error = svg_reference_box_walk(run, sub, NULL, &child_style, with_stroke, child_box, &child_has, depth + 1);
			if (error != 0)
				break;
			if (child_has)
				svg_bounds_transform(bounds, has, child_box, has_local ? &local : NULL);
		}
		free(copy);
		svg_view_width = saved_width;
		svg_view_height = saved_height;

		/*
		 * Converts the accumulated union to (x, y, width, height).
		 * Nested viewports map out to their parent's space when walked
		 * as descendants; the queried viewport itself stays inner.
		 */
		if (error == 0 && *has) {
			inner_box[0] = bounds[0];
			inner_box[1] = bounds[1];
			inner_box[2] = bounds[2] - bounds[0];
			inner_box[3] = bounds[3] - bounds[1];
			if (is_viewport && depth > 0) {
				*has = 0;
				svg_bounds_transform(bounds, has, inner_box, &viewport_matrix);
				box[0] = bounds[0];
				box[1] = bounds[1];
				box[2] = bounds[2] - bounds[0];
				box[3] = bounds[3] - bounds[1];
			} else {
				box[0] = inner_box[0];
				box[1] = inner_box[1];
				box[2] = inner_box[2];
				box[3] = inner_box[3];
			}
		}
		return error;
	}

	/* <use>: bounding box of its referenced target, shifted by x and y when evaluated as a child. */
	if (svg_name_is(element, "use") && run != NULL) {
		target = svg_use_target(run, element, depth);
		if (target == NULL || svg_use_circular(run, element, target))
			return 0;
		if (run->use_count >= SVG_USE_DEPTH)
			return 0;

		/* At the deepest <use> level, a target group whose children are all <use> or non-rendered elements produces no box. */
		if (run->use_count + 1 >= SVG_USE_DEPTH && svg_group_only_uses(target))
			return 0;

		/* Pushes the <use> copy onto the stack so target style resolution inherits from the <use>. */
		child_style = *style;
		child_style.opacity = 1.0f;
		child_style.geometry_zoom = 0.0f;
		hidden = 0;
		svg_style_read(target, &child_style, &hidden, 0);
		run->uses[run->use_count] = element;
		run->targets[run->use_count] = target;
		run->use_count++;
		copy = NULL;
		computed = svg_css_of(run, target, style->css, &copy, &child_style.css);
		if (computed != NULL)
			svg_css_apply(&child_style, target->node.document, computed, &hidden);
		child_has = 0;
		has_local = 0;
		if (!hidden) {
			has_local = svg_transform_of(target, computed, child_style.font_size, &local);
			error = svg_reference_box_walk(run, target, element, &child_style, with_stroke, child_box, &child_has, depth + 1);
		} else {
			error = 0;
		}
		run->use_count--;
		free(copy);

		/* Applies the target's transform and, for a nested <use>, the <use>'s own x and y offset. */
		if (error == 0 && child_has) {
			bounds[0] = 0.0f;
			bounds[1] = 0.0f;
			bounds[2] = 0.0f;
			bounds[3] = 0.0f;
			svg_bounds_transform(bounds, has, child_box, has_local ? &local : NULL);
			box[0] = bounds[0];
			box[1] = bounds[1];
			box[2] = bounds[2] - bounds[0];
			box[3] = bounds[3] - bounds[1];
			if (depth > 0) {
				box[0] += svg_geometry_of(element, style, SVG_GEOMETRY_X, 0.0f);
				box[1] += svg_geometry_of(element, style, SVG_GEOMETRY_Y, 0.0f);
			}
		}
		return error;
	}

	/* Leaf element: text box expanded by stroke-width when stroke-box is requested. */
	if (svg_name_is(element, "text")) {
		error = svg_text_box(run, element, style, box, has);
		if (error == 0 && *has && with_stroke && !style->stroke_none && style->stroke_width > 0.0f) {
			pad = style->stroke_width;
			box[0] -= pad;
			box[1] -= pad;
			box[2] += pad * 2.0f;
			box[3] += pad * 2.0f;
		}
		return error;
	}

	/* Leaf element: <image> resolves its rectangle from CSS, attributes, and the fetched picture's natural size. */
	if (svg_name_is(element, "image")) {
		child_has = svg_image_rect(run, element, style, box, NULL, NULL);
		if (child_has) {
			*has = 1;
		} else if (run != NULL) {
			run->box_unknown = 1;
		}
		return 0;
	}

	/* Leaf element: <foreignObject> uses its explicit rectangle (auto size is unknown). */
	if (svg_name_is(element, "foreignObject")) {
		x = svg_geometry_of(element, style, SVG_GEOMETRY_WIDTH, 0.0f);
		y = svg_geometry_of(element, style, SVG_GEOMETRY_HEIGHT, 0.0f);
		if (x > 0.0f && y > 0.0f) {
			box[0] = svg_geometry_of(element, style, SVG_GEOMETRY_X, 0.0f);
			box[1] = svg_geometry_of(element, style, SVG_GEOMETRY_Y, 0.0f);
			box[2] = x;
			box[3] = y;
			*has = 1;
		} else if (run != NULL) {
			run->box_unknown = 1;
		}
		return 0;
	}

	/* Leaf element: basic shape or path outline in local coordinates, expanded for stroke-box when requested. */
	identity.a = 1.0f;
	identity.b = 0.0f;
	identity.c = 0.0f;
	identity.d = 1.0f;
	identity.e = 0.0f;
	identity.f = 0.0f;
	memset(&shape, 0, sizeof(shape));
	error = svg_outline_of(element, &identity, style, &shape);
	if (error == 0 && shape.count > 0U) {
		svg_shape_user_bbox(&shape, &identity, box);
		*has = 1;
		if (with_stroke && !style->stroke_none && style->stroke_width > 0.0f) {
			if (svg_name_is(element, "rect") ||
			    svg_name_is(element, "circle") ||
			    svg_name_is(element, "ellipse")) {
				half = style->stroke_width * 0.5f;
				box[0] -= half;
				box[1] -= half;
				box[2] += style->stroke_width;
				box[3] += style->stroke_width;
			} else {
				error = svg_shape_stroke_bbox(&shape, style, box);
			}
		}
	}
	free(shape.points);
	return error;
}

/*
 * Finds the object bounding box (fill or stroke) of an element in its own user
 * space: shapes, paths, and text by outline, containers (<g>, <a>, <switch>,
 * <svg>, <symbol>) and <use> by the union of their rendered children's boxes.
 * Reports 0 or an error (ENOMEM); *found is 1 when a box was found.
 */
static int
svg_reference_box(
	struct svg_run *run,
	const struct dom_element *element,
	const struct svg_style *style,
	int with_stroke,
	float box[4],
	int *found)
{
	int has;
	int error;

	*found = 0;
	has = 0;
	if (run != NULL) {
		run->box_unknown = 0;
		if (run->root_clip_box && element == run->root) {
			box[0] = run->root_box[0];
			box[1] = run->root_box[1];
			box[2] = run->root_box[2];
			box[3] = run->root_box[3];
			*found = box[2] > 0.0f && box[3] > 0.0f;
			return 0;
		}
	}
	error = svg_reference_box_walk(run, element, NULL, style, with_stroke, box, &has, 0);
	if (error != 0)
		return error;
	*found = has;
	return 0;
}

/* Adds a point to a shape, transformed into device space; flags are SVG_POINT_BEGIN and SVG_POINT_SMOOTH. */
static int
svg_shape_point(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	float x,
	float y,
	int flags)
{
	struct svg_point *grown;
	size_t capacity;

	if (shape->count >= SVG_POINTS_MAX)
		return 0;
	if (shape->count == shape->capacity) {
		capacity = shape->capacity == 0U ? 64U : shape->capacity * 2U;
		grown = realloc(shape->points, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		shape->points = grown;
		shape->capacity = capacity;
	}
	shape->points[shape->count].x = matrix->a * x + matrix->c * y + matrix->e;
	shape->points[shape->count].y = matrix->b * x + matrix->d * y + matrix->f;
	shape->points[shape->count].begin = (flags & SVG_POINT_BEGIN) != 0;
	shape->points[shape->count].closed = 0;
	shape->points[shape->count].smooth = (flags & SVG_POINT_SMOOTH) != 0;
	shape->count++;
	return 0;
}

/* Adds an elliptical arc, as the SVG implementation notes' endpoint-to-center conversion gives it. */
static int
svg_shape_arc(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	float x0,
	float y0,
	float rx,
	float ry,
	float rotation,
	int large,
	int sweep,
	float x1,
	float y1)
{
	double cos_phi;
	double sin_phi;
	double dx;
	double dy;
	double x1p;
	double y1p;
	double lambda;
	double numerator;
	double denominator;
	double factor;
	double cxp;
	double cyp;
	double cx;
	double cy;
	double theta;
	double delta;
	double ux;
	double uy;
	double vx;
	double vy;
	double angle;
	int steps;
	int index;
	int error;

	/* A zero radius or no movement is a line. */
	rx = fabsf(rx);
	ry = fabsf(ry);
	if ((x0 == x1 && y0 == y1))
		return 0;
	if (rx == 0.0f || ry == 0.0f)
		return svg_shape_point(shape, matrix, x1, y1, 0);

	cos_phi = cos((double)rotation * 3.14159265358979 / 180.0);
	sin_phi = sin((double)rotation * 3.14159265358979 / 180.0);
	dx = ((double)x0 - (double)x1) / 2.0;
	dy = ((double)y0 - (double)y1) / 2.0;
	x1p = cos_phi * dx + sin_phi * dy;
	y1p = -sin_phi * dx + cos_phi * dy;

	/* Radii too small to reach are scaled up. */
	lambda = (x1p * x1p) / ((double)rx * rx) + (y1p * y1p) / ((double)ry * ry);
	if (lambda > 1.0) {
		rx = (float)((double)rx * sqrt(lambda));
		ry = (float)((double)ry * sqrt(lambda));
	}

	/* The center. */
	numerator = (double)rx * rx * ry * ry - (double)rx * rx * y1p * y1p - (double)ry * ry * x1p * x1p;
	denominator = (double)rx * rx * y1p * y1p + (double)ry * ry * x1p * x1p;
	factor = 0.0;
	if (denominator != 0.0 && numerator > 0.0)
		factor = sqrt(numerator / denominator);
	if (large == sweep)
		factor = -factor;
	cxp = factor * (double)rx * y1p / (double)ry;
	cyp = -factor * (double)ry * x1p / (double)rx;
	cx = cos_phi * cxp - sin_phi * cyp + ((double)x0 + (double)x1) / 2.0;
	cy = sin_phi * cxp + cos_phi * cyp + ((double)y0 + (double)y1) / 2.0;

	/* The start angle and the sweep. */
	ux = (x1p - cxp) / (double)rx;
	uy = (y1p - cyp) / (double)ry;
	vx = (-x1p - cxp) / (double)rx;
	vy = (-y1p - cyp) / (double)ry;
	theta = atan2(uy, ux);
	delta = atan2(vy, vx) - theta;
	if (!sweep && delta > 0.0)
		delta -= 2.0 * 3.14159265358979;
	else if (sweep && delta < 0.0)
		delta += 2.0 * 3.14159265358979;

	/* Points along it (none when the sweep is not a number, as an end out of range makes it). */
	steps = 0;
	if (fabs(delta) < 4.0 * 3.14159265358979)
		steps = (int)(fabs(delta) / (3.14159265358979 / 2.0) * (double)SVG_CURVE_STEPS) + 1;
	for (index = 1; index <= steps; index++) {
		angle = theta + delta * (double)index / (double)steps;
		error = svg_shape_point(shape, matrix,
					(float)(cx + (double)rx * cos(angle) * cos_phi - (double)ry * sin(angle) * sin_phi),
					(float)(cy + (double)rx * cos(angle) * sin_phi + (double)ry * sin(angle) * cos_phi),
					SVG_POINT_SMOOTH);
		if (error != 0)
			return error;
	}
	return svg_shape_point(shape, matrix, x1, y1, 0);
}

/* Adds a closed ellipse. */
static int
svg_shape_ellipse(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	float cx,
	float cy,
	float rx,
	float ry)
{
	int steps;
	int index;
	int error;
	double angle;

	steps = SVG_CURVE_STEPS * 4;
	for (index = 0; index < steps; index++) {
		angle = 2.0 * 3.14159265358979 * (double)index / (double)steps;
		error = svg_shape_point(shape, matrix, cx + rx * (float)cos(angle), cy + ry * (float)sin(angle), (index == 0 ? SVG_POINT_BEGIN : 0) | SVG_POINT_SMOOTH);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Adds a rectangle, its corners rounded by rx and ry. */
static int
svg_shape_rect(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	float x,
	float y,
	float width,
	float height,
	float rx,
	float ry)
{
	double angle;
	float corner_x;
	float corner_y;
	int corner;
	int step;
	int error;

	/* The radii are at most half of the sides. */
	if (rx > width / 2.0f)
		rx = width / 2.0f;
	if (ry > height / 2.0f)
		ry = height / 2.0f;

	/* Square corners. */
	if (rx <= 0.0f || ry <= 0.0f) {
		error = svg_shape_point(shape, matrix, x, y, 1);
		if (error == 0)
			error = svg_shape_point(shape, matrix, x + width, y, 0);
		if (error == 0)
			error = svg_shape_point(shape, matrix, x + width, y + height, 0);
		if (error == 0)
			error = svg_shape_point(shape, matrix, x, y + height, 0);
		return error;
	}

	/* From the left end of the top side (where its dashes start), four quarter ellipses from the top right clockwise. */
	error = svg_shape_point(shape, matrix, x + rx, y, SVG_POINT_BEGIN | SVG_POINT_SMOOTH);
	if (error != 0)
		return error;
	for (corner = 0; corner < 4; corner++) {
		corner_x = (corner == 0 || corner == 1) ? x + width - rx : x + rx;
		corner_y = (corner == 0 || corner == 3) ? y + ry : y + height - ry;
		for (step = 0; step <= SVG_CURVE_STEPS; step++) {
			angle = ((double)corner * 90.0 - 90.0 + 90.0 * (double)step / (double)SVG_CURVE_STEPS) * 3.14159265358979 / 180.0;
			error = svg_shape_point(shape, matrix, corner_x + rx * (float)cos(angle), corner_y + ry * (float)sin(angle), SVG_POINT_SMOOTH);
			if (error != 0)
				return error;
		}
	}
	return 0;
}

/* Adds the points of a polygon's points attribute. */
static int
svg_shape_points(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	const char *text)
{
	const char *cursor;
	float x;
	float y;
	int first;
	int error;

	/* A list with something not a number in it (other than a last x alone) gives no points. */
	cursor = text;
	while (svg_number(&cursor, &x) && svg_number(&cursor, &y))
		;
	svg_skip(&cursor);
	if (*cursor != '\0')
		return 0;

	cursor = text;
	first = 1;
	while (svg_number(&cursor, &x) && svg_number(&cursor, &y)) {
		error = svg_shape_point(shape, matrix, x, y, first);
		if (error != 0)
			return error;
		first = 0;
	}
	return 0;
}

/* Reads one arc flag (a single 0 or 1, which may touch the next number). */
static int
svg_flag(
	const char **cursor,
	int *flag)
{
	svg_skip(cursor);
	if (**cursor != '0' && **cursor != '1')
		return 0;
	*flag = **cursor == '1';
	(*cursor)++;
	return 1;
}

/* Adds the outline of a path's d attribute. */
static int
svg_shape_path(
	struct svg_shape *shape,
	const struct svg_matrix *matrix,
	const char *text)
{
	const char *cursor;
	char command;
	char previous;
	float x;
	float y;
	float start_x;
	float start_y;
	float control_x;
	float control_y;
	float values[7];
	float x1;
	float y1;
	float x2;
	float y2;
	float t;
	float u;
	int large;
	int sweep;
	int step;
	int relative;
	int count;
	int error;
	int need_begin;
	size_t begin_index;

	x = 0.0f;
	y = 0.0f;
	start_x = 0.0f;
	start_y = 0.0f;
	control_x = 0.0f;
	control_y = 0.0f;
	previous = 0;
	command = 0;
	need_begin = 1;
	cursor = text;
	for (;;) {
		svg_skip(&cursor);
		if (*cursor == '\0')
			break;

		/* A command letter, or the previous command repeated by more numbers. */
		if ((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z')) {
			command = *cursor;
			cursor++;
			if (command == 'z' || command == 'Z') {
				for (begin_index = shape->count; begin_index > 0; begin_index--) {
					if (shape->points[begin_index - 1U].begin) {
						shape->points[begin_index - 1U].closed = 1;
						break;
					}
				}
				x = start_x;
				y = start_y;
				need_begin = 1;
				previous = 'z';
				continue;
			}
		} else if (command == 0 || command == 'z' || command == 'Z') {
			break;
		} else if (command == 'M') {
			command = 'L';
		} else if (command == 'm') {
			command = 'l';
		}
		relative = command >= 'a';
		count = 0;
		switch (command | 0x20) {
		case 'm':
		case 'l':
		case 't':
			count = 2;
			break;
		case 'h':
		case 'v':
			count = 1;
			break;
		case 'c':
			count = 6;
			break;
		case 's':
		case 'q':
			count = 4;
			break;
		case 'a':
			count = 7;
			break;
		default:
			return 0;
		}

		/* The command's numbers (an arc's flags are single digits). */
		for (step = 0; step < count; step++) {
			if ((command | 0x20) == 'a' && (step == 3 || step == 4)) {
				int flag;

				flag = 0;
				if (!svg_flag(&cursor, &flag))
					return 0;
				values[step] = (float)flag;
			} else if (!svg_number(&cursor, &values[step])) {
				return 0;
			}
		}

		/* The command. */
		switch (command | 0x20) {
		case 'm':
			if (relative) {
				values[0] += x;
				values[1] += y;
			}
			x = values[0];
			y = values[1];
			start_x = x;
			start_y = y;
			error = svg_shape_point(shape, matrix, x, y, 1);
			need_begin = 0;
			break;
		case 'l':
		case 'h':
		case 'v':
			if ((command | 0x20) == 'h') {
				values[0] = relative ? x + values[0] : values[0];
				values[1] = y;
			} else if ((command | 0x20) == 'v') {
				values[1] = relative ? y + values[0] : values[0];
				values[0] = x;
			} else if (relative) {
				values[0] += x;
				values[1] += y;
			}
			error = 0;
			if (need_begin)
				error = svg_shape_point(shape, matrix, x, y, 1);
			need_begin = 0;
			x = values[0];
			y = values[1];
			if (error == 0)
				error = svg_shape_point(shape, matrix, x, y, 0);
			break;
		case 'c':
		case 's':
			if ((command | 0x20) == 'c') {
				x1 = relative ? x + values[0] : values[0];
				y1 = relative ? y + values[1] : values[1];
				x2 = relative ? x + values[2] : values[2];
				y2 = relative ? y + values[3] : values[3];
				values[4] = relative ? x + values[4] : values[4];
				values[5] = relative ? y + values[5] : values[5];
			} else {
				x1 = x;
				y1 = y;
				if (previous == 'c' || previous == 's') {
					x1 = 2.0f * x - control_x;
					y1 = 2.0f * y - control_y;
				}
				x2 = relative ? x + values[0] : values[0];
				y2 = relative ? y + values[1] : values[1];
				values[4] = relative ? x + values[2] : values[2];
				values[5] = relative ? y + values[3] : values[3];
			}
			error = 0;
			if (need_begin)
				error = svg_shape_point(shape, matrix, x, y, 1);
			need_begin = 0;
			for (step = 1; step <= SVG_CURVE_STEPS && error == 0; step++) {
				t = (float)step / (float)SVG_CURVE_STEPS;
				u = 1.0f - t;
				error = svg_shape_point(shape, matrix,
							u * u * u * x + 3.0f * u * u * t * x1 + 3.0f * u * t * t * x2 + t * t * t * values[4],
							u * u * u * y + 3.0f * u * u * t * y1 + 3.0f * u * t * t * y2 + t * t * t * values[5],
							step < SVG_CURVE_STEPS ? SVG_POINT_SMOOTH : 0);
			}
			control_x = x2;
			control_y = y2;
			x = values[4];
			y = values[5];
			break;
		case 'q':
		case 't':
			if ((command | 0x20) == 'q') {
				x1 = relative ? x + values[0] : values[0];
				y1 = relative ? y + values[1] : values[1];
				values[2] = relative ? x + values[2] : values[2];
				values[3] = relative ? y + values[3] : values[3];
			} else {
				x1 = x;
				y1 = y;
				if (previous == 'q' || previous == 't') {
					x1 = 2.0f * x - control_x;
					y1 = 2.0f * y - control_y;
				}
				values[2] = relative ? x + values[0] : values[0];
				values[3] = relative ? y + values[1] : values[1];
			}
			error = 0;
			if (need_begin)
				error = svg_shape_point(shape, matrix, x, y, 1);
			need_begin = 0;
			for (step = 1; step <= SVG_CURVE_STEPS && error == 0; step++) {
				t = (float)step / (float)SVG_CURVE_STEPS;
				u = 1.0f - t;
				error = svg_shape_point(shape, matrix,
							u * u * x + 2.0f * u * t * x1 + t * t * values[2],
							u * u * y + 2.0f * u * t * y1 + t * t * values[3],
							step < SVG_CURVE_STEPS ? SVG_POINT_SMOOTH : 0);
			}
			control_x = x1;
			control_y = y1;
			x = values[2];
			y = values[3];
			break;
		default:
			/* An arc. */
			large = values[3] != 0.0f;
			sweep = values[4] != 0.0f;
			if (relative) {
				values[5] += x;
				values[6] += y;
			}
			error = 0;
			if (need_begin)
				error = svg_shape_point(shape, matrix, x, y, 1);
			need_begin = 0;
			if (error == 0)
				error = svg_shape_arc(shape, matrix, x, y, values[0], values[1], values[2], large, sweep, values[5], values[6]);
			x = values[5];
			y = values[6];
			break;
		}
		if (error != 0)
			return error;
		previous = (char)(command | 0x20);
	}
	return 0;
}

/* Tells whether a shape, every subpath closed, covers a point by the fill rule. */
static int
svg_shape_covers(
	const struct svg_shape *shape,
	float x,
	float y,
	enum svg_rule rule)
{
	const struct svg_point *from;
	const struct svg_point *to;
	size_t first;
	size_t point;
	int winding;
	int crossings;

	winding = 0;
	crossings = 0;
	first = 0;
	for (point = 0; point < shape->count; point++) {
		/* Each edge to the next point, the last of a subpath back to its first. */
		if (shape->points[point].begin)
			first = point;
		from = &shape->points[point];
		if (point + 1U < shape->count && !shape->points[point + 1U].begin)
			to = &shape->points[point + 1U];
		else
			to = &shape->points[first];

		/* An edge that crosses the point's row right of it counts, by its direction. */
		if ((from->y <= y) == (to->y <= y))
			continue;
		if (from->x + (y - from->y) * (to->x - from->x) / (to->y - from->y) <= x)
			continue;
		crossings++;
		winding += to->y > from->y ? 1 : -1;
	}
	return rule == SVG_EVENODD ? (crossings & 1) != 0 : winding != 0;
}

/* Fills a shape (all subpaths together) with a color by scanlines, compositing into the canvas. */
static int
svg_fill(
	struct svg_canvas *canvas,
	const struct svg_shape *shape,
	uint32_t color,
	float alpha,
	enum svg_rule rule)
{
	return svg_fill_source(canvas, shape, color, alpha, rule, NULL);
}

/* Fills a shape with a color, or with the texels of a source bitmap when there is one (then the color is not used). */
static int
svg_fill_source(
	struct svg_canvas *canvas,
	const struct svg_shape *shape,
	uint32_t color,
	float alpha,
	enum svg_rule rule,
	const struct svg_source *source)
{
	/* A hit test only asks whether the shape covers its point. */
	if (canvas->run->hit_mode) {
		if (svg_shape_covers(shape, canvas->run->hit_x, canvas->run->hit_y, rule))
			canvas->run->hit_covered = 1;
		return 0;
	}

	return canvas->sink->fill(canvas, shape, color, alpha, rule, source);
}

/* The CPU sink's fill: scans the shape and composites each row it touches into the canvas. */
static int
svg_cpu_fill(
	struct svg_canvas *canvas,
	const struct svg_shape *shape,
	uint32_t color,
	float alpha,
	enum svg_rule rule,
	const struct svg_source *source)
{
	struct svg_row_context context;
	int error;

	/* The first shape on a layer makes its pixels. */
	error = svg_cpu_ready(canvas);
	if (error != 0)
		return error;

	/* The rows the shape touches. */
	context.canvas = canvas;
	context.color = color;
	context.alpha = alpha;
	context.source = source;
	return svg_scan(canvas->width, canvas->height, canvas->coverage, shape, rule, svg_cpu_row, &context);
}

/* Composites one row of a scan into the canvas, and counts its pixels. */
static void
svg_cpu_row(
	void *context,
	int row,
	int left,
	int right,
	const float *coverage)
{
	struct svg_row_context *fill;

	(void)coverage;
	fill = context;
	svg_composite_row(fill->canvas, row, left, right, fill->color, fill->alpha, fill->source);
	wb_stats_add(WB_STAT_SVG_RASTER_PIXELS, right - left);
}

/* Orders two edges by their upper ends (qsort). */
static int
svg_edge_order(
	const void *a,
	const void *b)
{
	const struct svg_edge *first;
	const struct svg_edge *second;

	first = a;
	second = b;

	/* The one that starts higher comes first. */
	if (first->y0 < second->y0)
		return -1;
	if (first->y0 > second->y0)
		return 1;

	/* Edges that start at the same height are in any order. */
	return 0;
}

/*
 * Orders two crossings by where they are (qsort): one that is not a number,
 * as an edge's slope that overflowed gives, comes after every number, so that
 * the order is a total one.
 */
static int
svg_crossing_order(
	const void *a,
	const void *b)
{
	const struct svg_crossing *first;
	const struct svg_crossing *second;
	int first_unknown;
	int second_unknown;

	first = a;
	second = b;

	/* Puts what is not a number last. */
	first_unknown = isnan(first->x) ? 1 : 0;
	second_unknown = isnan(second->x) ? 1 : 0;
	if (first_unknown != second_unknown)
		return first_unknown - second_unknown;
	if (first_unknown)
		return 0;

	/* The one further left comes first. */
	if (first->x < second->x)
		return -1;
	if (first->x > second->x)
		return 1;

	/* Crossings at the same place are in any order. */
	return 0;
}

/*
 * Scans a shape (all subpaths together) into rows of coverage of a canvas of
 * width by height pixels: for each row the shape touches, coverage (width + 2
 * floats) holds the row's coverage, and emit is called with it and the columns
 * [left, right) the shape can cover (coverage outside them is not written).
 *
 * Returns 0, or ENOMEM.
 */
static int
svg_scan(
	int width,
	int height,
	float *coverage,
	const struct svg_shape *shape,
	enum svg_rule rule,
	void (*emit)(void *context, int row, int left, int right, const float *coverage),
	void *context)
{
	struct svg_edge *edges;
	const struct svg_edge *edge;
	struct svg_crossing *crossings;
	struct svg_crossing swap;
	size_t edge_count;
	size_t edge_next;
	size_t cross_count;
	size_t index;
	size_t inner;
	size_t first;
	size_t last;
	size_t next;
	size_t point;
	size_t kept;
	float top;
	float bottom;
	float x_min;
	float x_max;
	float y_min;
	float y_max;
	float scan_y;
	float start;
	float end;
	int left;
	int right;
	int row;
	int row_first;
	int row_last;
	int sub;
	int winding;
	int inside;
	int pixel;
	int pixel_end;
	int touched;

	/* A point, or an extent, that is not a finite number gives no pixel: the shape is not drawn. */
	x_min = 0.0f;
	x_max = 0.0f;
	y_min = 0.0f;
	y_max = 0.0f;
	for (point = 0; point < shape->count; point++) {
		if (!isfinite(shape->points[point].x) || !isfinite(shape->points[point].y))
			return 0;
		if (point == 0U || shape->points[point].x < x_min)
			x_min = shape->points[point].x;
		if (point == 0U || shape->points[point].x > x_max)
			x_max = shape->points[point].x;
		if (point == 0U || shape->points[point].y < y_min)
			y_min = shape->points[point].y;
		if (point == 0U || shape->points[point].y > y_max)
			y_max = shape->points[point].y;
	}
	if (!isfinite(x_max - x_min) || !isfinite(y_max - y_min))
		return 0;

	/* The edges: every subpath is closed, horizontal edges dropped, the upper end first. */
	edges = malloc(shape->count * sizeof(*edges));
	crossings = malloc(shape->count * sizeof(*crossings));
	if (edges == NULL || crossings == NULL) {
		free(edges);
		free(crossings);
		return ENOMEM;
	}
	edge_count = 0;
	top = 1.0e9f;
	bottom = -1.0e9f;
	first = 0;
	while (first < shape->count) {
		/* One subpath: from its first point up to the next subpath's. */
		last = first + 1U;
		while (last < shape->count && !shape->points[last].begin)
			last++;
		for (point = first; point < last; point++) {
			/* The edge to the next point, the last one closing back to the first. */
			next = point + 1U;
			if (next >= last)
				next = first;
			if (shape->points[point].y == shape->points[next].y)
				continue;
			if (shape->points[point].y < shape->points[next].y) {
				edges[edge_count].x0 = shape->points[point].x;
				edges[edge_count].y0 = shape->points[point].y;
				edges[edge_count].x1 = shape->points[next].x;
				edges[edge_count].y1 = shape->points[next].y;
				edges[edge_count].direction = 1;
			} else {
				edges[edge_count].x0 = shape->points[next].x;
				edges[edge_count].y0 = shape->points[next].y;
				edges[edge_count].x1 = shape->points[point].x;
				edges[edge_count].y1 = shape->points[point].y;
				edges[edge_count].direction = -1;
			}
			if (edges[edge_count].y0 < top)
				top = edges[edge_count].y0;
			if (edges[edge_count].y1 > bottom)
				bottom = edges[edge_count].y1;
			edge_count++;
		}
		first = last;
	}

	/* The rows the shape touches, kept inside the canvas while still a float (a value out of range cannot be turned into an int). */
	if (top < 0.0f)
		top = 0.0f;
	if (top > (float)height)
		top = (float)height;
	if (bottom < 0.0f)
		bottom = 0.0f;
	if (bottom > (float)height)
		bottom = (float)height;
	row_first = (int)floorf(top);
	row_last = (int)ceilf(bottom);

	/* The columns it can cover, likewise, and one more on each side for what rounding moves a crossing by. */
	if (x_min >= (float)width || x_max <= 0.0f)
		row_last = row_first;
	left = 0;
	if (x_min > 1.0f && x_min < (float)width)
		left = (int)floorf(x_min) - 1;
	right = width;
	if (x_max > 0.0f && x_max < (float)width - 1.0f)
		right = (int)ceilf(x_max) + 1;

	/* The edges by their upper ends: those the scan has reached and not yet passed are in crossings, by x. */
	qsort(edges, edge_count, sizeof(*edges), svg_edge_order);
	edge_next = 0;
	cross_count = 0;
	for (row = row_first; row < row_last; row++) {
		touched = 0;
		memset(coverage + left, 0, ((size_t)(right - left) + 2U) * sizeof(float));
		for (sub = 0; sub < SVG_SUBLINES; sub++) {
			scan_y = (float)row + ((float)sub + 0.5f) / (float)SVG_SUBLINES;

			/* The edges the sub-scanline crosses: the last one's it has not passed, and those it reaches. */
			kept = 0;
			for (index = 0; index < cross_count; index++) {
				if (scan_y < crossings[index].edge->y1) {
					crossings[kept].edge = crossings[index].edge;
					kept++;
				}
			}
			cross_count = kept;
			for (; edge_next < edge_count && edges[edge_next].y0 <= scan_y; edge_next++) {
				if (scan_y < edges[edge_next].y1) {
					crossings[cross_count].edge = &edges[edge_next];
					cross_count++;
				}
			}

			/* Where it crosses them, by x (nearly in order already, from the last sub-scanline). */
			for (index = 0; index < cross_count; index++) {
				edge = crossings[index].edge;
				crossings[index].x = edge->x0 + (scan_y - edge->y0) * (edge->x1 - edge->x0) / (edge->y1 - edge->y0);
			}

			/* Many edges reached at once (the dashes of a level line) can be in any order, which the pass below is slow for. */
			if (cross_count - kept > SVG_CROSSINGS_SORTED)
				qsort(crossings, cross_count, sizeof(*crossings), svg_crossing_order);

			/* Puts the few that are out of order in their places. */
			for (index = 1; index < cross_count; index++) {
				for (inner = index; inner > 0U && crossings[inner - 1U].x > crossings[inner].x; inner--) {
					swap = crossings[inner];
					crossings[inner] = crossings[inner - 1U];
					crossings[inner - 1U] = swap;
				}
			}

			/* The spans inside, by the rule. */
			winding = 0;
			for (index = 0; index + 1U < cross_count; index++) {
				winding += crossings[index].edge->direction;
				inside = rule == SVG_EVENODD ? ((index & 1U) == 0U) : (winding != 0);
				if (!inside)
					continue;
				start = crossings[index].x;
				end = crossings[index + 1U].x;
				/* A crossing that is not a number (an edge's slope can overflow) gives no pixel. */
				if (!(end > (float)left) || !(start < (float)right))
					continue;
				if (start < (float)left)
					start = (float)left;
				if (end > (float)right)
					end = (float)right;
				pixel = (int)start;
				pixel_end = (int)end;
				touched = 1;
				if (pixel == pixel_end) {
					coverage[pixel] += (end - start) / (float)SVG_SUBLINES;
				} else {
					coverage[pixel] += ((float)(pixel + 1) - start) / (float)SVG_SUBLINES;
					for (pixel++; pixel < pixel_end; pixel++)
						coverage[pixel] += 1.0f / (float)SVG_SUBLINES;
					coverage[pixel_end] += (end - (float)pixel_end) / (float)SVG_SUBLINES;
				}
			}
		}
		if (touched)
			emit(context, row, left, right, coverage);
	}

	/* Succeeded: the shape is drawn. */
	free(edges);
	free(crossings);
	return 0;
}

/* Composites a color (or the texels of a source bitmap, or the colors of a gradient or a tile) over the columns [left, right) of a row with the row's coverage (premultiplied "over"). */
static void
svg_composite_row(
	struct svg_canvas *canvas,
	int row,
	int left,
	int right,
	uint32_t color,
	float alpha,
	const struct svg_source *source)
{
	float *pixel;
	float source_alpha;
	float red;
	float green;
	float blue;
	float cover;
	float user_x;
	float user_y;
	float texel_x;
	float texel_y;
	uint32_t texel;
	int column;
	int dark;

	/*
	 * A cover's other shapes are black on its drawing of the box, their coverage their own: what is painted after its
	 * foreignObject hides it.  Drawn alone over the box they keep their colors, as does what a clip path or a mask is
	 * made of.
	 */
	dark = canvas->run->cover != NULL && !canvas->run->front && !canvas->run->covering && canvas->run->clip_count == 0;
	red = (float)((color >> 16) & 0xffU) / 255.0f;
	green = (float)((color >> 8) & 0xffU) / 255.0f;
	blue = (float)(color & 0xffU) / 255.0f;
	alpha *= (float)(color >> 24) / 255.0f;
	if (row < canvas->top)
		canvas->top = row;
	if (row + 1 > canvas->bottom)
		canvas->bottom = row + 1;
	if (left < canvas->left)
		canvas->left = left;
	if (right > canvas->right)
		canvas->right = right;
	for (column = left; column < right; column++) {
		cover = canvas->coverage[column];
		if (cover <= 0.0f)
			continue;
		if (cover > 1.0f)
			cover = 1.0f;
		source_alpha = cover * alpha;

		/* A source bitmap gives the pixel's color: the texel under the pixel's centre. */
		if (source != NULL && source->gradient != NULL) {
			float rgba[4];

			user_x = source->inverse.a * ((float)column + 0.5f) + source->inverse.c * ((float)row + 0.5f) + source->inverse.e;
			user_y = source->inverse.b * ((float)column + 0.5f) + source->inverse.d * ((float)row + 0.5f) + source->inverse.f;
			svg_gradient_at(source->gradient, user_x, user_y, rgba);
			red = rgba[0];
			green = rgba[1];
			blue = rgba[2];
			source_alpha = cover * alpha * rgba[3];
		} else if (source != NULL && source->tile != NULL) {
			float rgba[4];

			user_x = source->inverse.a * ((float)column + 0.5f) + source->inverse.c * ((float)row + 0.5f) + source->inverse.e;
			user_y = source->inverse.b * ((float)column + 0.5f) + source->inverse.d * ((float)row + 0.5f) + source->inverse.f;
			svg_tile_at(source->tile, user_x, user_y, rgba);
			red = 0.0f;
			green = 0.0f;
			blue = 0.0f;
			if (rgba[3] > 0.0f) {
				red = rgba[0] / rgba[3];
				green = rgba[1] / rgba[3];
				blue = rgba[2] / rgba[3];
			}
			source_alpha = cover * alpha * fminf(rgba[3], 1.0f);
		} else if (source != NULL) {
			user_x = source->inverse.a * ((float)column + 0.5f) + source->inverse.c * ((float)row + 0.5f) + source->inverse.e;
			user_y = source->inverse.b * ((float)column + 0.5f) + source->inverse.d * ((float)row + 0.5f) + source->inverse.f;
			texel_x = floorf((user_x - source->x) * (float)source->bitmap->width / source->width);
			texel_y = floorf((user_y - source->y) * (float)source->bitmap->height / source->height);

			/* Kept inside the bitmap while still a float (a value out of range or not a number cannot be turned into an int). */
			if (!(texel_x >= 0.0f))
				texel_x = 0.0f;
			if (texel_x > (float)(source->bitmap->width - 1))
				texel_x = (float)(source->bitmap->width - 1);
			if (!(texel_y >= 0.0f))
				texel_y = 0.0f;
			if (texel_y > (float)(source->bitmap->height - 1))
				texel_y = (float)(source->bitmap->height - 1);
			texel = source->bitmap->pixels[(size_t)(int)texel_y * (size_t)source->bitmap->width + (size_t)(int)texel_x];
			red = (float)((texel >> 16) & 0xffU) / 255.0f;
			green = (float)((texel >> 8) & 0xffU) / 255.0f;
			blue = (float)(texel & 0xffU) / 255.0f;
			source_alpha = cover * alpha * (float)(texel >> 24) / 255.0f;
		}
		if (dark) {
			red = 0.0f;
			green = 0.0f;
			blue = 0.0f;
		}
		pixel = &canvas->pixels[((size_t)row * (size_t)canvas->width + (size_t)column) * 4U];
		pixel[0] = red * source_alpha + pixel[0] * (1.0f - source_alpha);
		pixel[1] = green * source_alpha + pixel[1] * (1.0f - source_alpha);
		pixel[2] = blue * source_alpha + pixel[2] * (1.0f - source_alpha);
		pixel[3] = source_alpha + pixel[3] * (1.0f - source_alpha);
	}
}

/* Inverts an affine transform; 0 when it has no inverse (it collapses the plane). */
static int
svg_matrix_invert(
	const struct svg_matrix *matrix,
	struct svg_matrix *inverse)
{
	float determinant;

	/* A transform that flattens the picture has no inverse. */
	determinant = matrix->a * matrix->d - matrix->b * matrix->c;
	if (fabsf(determinant) < 1.0e-12f)
		return 0;
	inverse->a = matrix->d / determinant;
	inverse->b = -matrix->b / determinant;
	inverse->c = -matrix->c / determinant;
	inverse->d = matrix->a / determinant;
	inverse->e = (matrix->c * matrix->f - matrix->d * matrix->e) / determinant;
	inverse->f = (matrix->b * matrix->e - matrix->a * matrix->f) / determinant;
	return 1;
}

/*
 * Gets the computed style of an HTML element inside the svg: the styles of
 * the elements from the root down to it are worked out in turn (the engine
 * keeps them for later), two scratch styles taking turns so that a parent's
 * is not overwritten; for an element outside the root (a gradient's stop in
 * another svg of the page), from the document's element down.  ENOENT when
 * the picture has no engine, or the element is not in the document within
 * the limit.
 */
static int
svg_css_style(
	const struct svg_run *run,
	struct dom_element *node,
	struct css_style *scratch,
	const struct css_style **out)
{
	struct dom_element *chain[SVG_ANCESTORS_MAX];
	struct dom_node *up;
	const struct css_style *parent;
	const struct css_style *got;
	int count;
	int index;
	int turn;
	int error;

	/* The ancestors up to the root (for an element outside it, up to the document), the nearest first. */
	if (run->css == NULL || run->root_style == NULL || run->root == NULL)
		return ENOENT;
	count = 0;
	up = &node->node;
	while (up != NULL && up != &run->root->node && up->type == DOM_ELEMENT) {
		if (count >= SVG_ANCESTORS_MAX)
			return ENOENT;
		chain[count] = (struct dom_element *)up;
		count++;
		up = up->parent;
	}
	if (up == NULL || (up != &run->root->node && up->type != DOM_DOCUMENT))
		return ENOENT;

	/* Each one's style from the root's down (from none at the document's element). */
	parent = up == &run->root->node ? run->root_style : NULL;
	turn = 0;
	for (index = count - 1; index >= 0; index--) {
		error = css_engine_restyle(run->css, chain[index], parent, &scratch[turn], &got);
		if (error == ENOENT) {
			error = css_engine_compute(run->css, chain[index], parent, &scratch[turn]);
			got = &scratch[turn];
		}
		if (error != 0)
			return error;
		parent = got;
		turn ^= 1;
	}

	/* Succeeded: the element's style. */
	*out = parent;
	return 0;
}

/*
 * Gets an SVG element's computed style, from its parent's that the engine
 * keeps (NULL: from the root's down), for its drawing; kept is set to it when
 * the engine keeps it too (it lasts for the whole drawing), else to NULL.
 * NULL when its CSS is not looked at: the picture has no engine, or the
 * element is drawn into a clip path (only its outline counts).  An element
 * drawn for a <use> is styled as the use's copy of it, from its parent's style
 * in the copy (the use's for the top): the style goes into copy (allocated
 * when NULL, freed by the caller), which kept is set to.  Such a copy comes
 * out the same while its parent's does, the markup does and the element's
 * own style stays current in the engine (a change of the rules, of the
 * element's state or of what it is measured against makes that stale, which
 * moves the engine's svg_epoch).
 */
static const struct css_style *
svg_css_of(
	struct svg_run *run,
	const struct dom_element *element,
	const struct css_style *parent,
	struct css_style **copy,
	const struct css_style **kept)
{
	const struct css_style *got;
	int error;

	*kept = NULL;
	if (run->css == NULL || run->scratch == NULL)
		return NULL;
	if (run->use_count > run->use_styled) {
		if (parent == NULL)
			return NULL;
		if (*copy == NULL)
			*copy = malloc(sizeof(**copy));
		if (!css_engine_style_current(run->css, element))
			run->computed = 1;
		if (*copy == NULL || css_engine_compute_copy(run->css, (struct dom_element *)element, run->targets[run->use_count - 1], parent, *copy) != 0)
			return NULL;
		*kept = *copy;
		return *copy;
	}
	if (parent != NULL && css_engine_restyle(run->css, (struct dom_element *)element, parent, run->scratch, &got) == 0) {
		*kept = got;
		return got;
	}
	run->computed = 1;
	error = svg_css_style(run, (struct dom_element *)element, run->scratch, &got);
	if (error != 0)
		return NULL;

	/* One the engine keeps is also what the element's children, and a use drawn in it, are styled from. */
	if (got != &run->scratch[0] && got != &run->scratch[1])
		*kept = got;
	return got;
}

/*
 * Takes an SVG element's color, fill, stroke and their properties, text
 * anchor and baseline, font, visibility and display from its computed
 * style, where the page's style sheets, its style attribute and its
 * presentation attributes meet; a display="none" attribute is kept.
 */
static void
svg_css_apply(
	struct svg_style *style,
	struct dom_document *document,
	const struct css_style *computed,
	int *hidden)
{
	unsigned dash_index;
	unsigned dash_limit;
	float diagonal;
	float zoom;

	/* The engine's lengths are under the zoom; user units are not. */
	zoom = computed->zoom_eff > 0.0f ? computed->zoom_eff : 1.0f;
	style->color = computed->color;
	if (computed->fill_url != NULL) {
		svg_ref_from_atom(style->fill_ref, document, computed->fill_url);
		style->fill_none = 0;
		style->fill_fallback = computed->fill_kind != CSS_PAINT_NONE;
		style->fill_current = computed->fill_kind == CSS_PAINT_CURRENT;
		if (computed->fill_kind == CSS_PAINT_COLOR)
			style->fill = computed->fill_color;
	} else {
		style->fill_ref[0] = '\0';
		style->fill_none = computed->fill_kind == CSS_PAINT_NONE;
		style->fill_current = computed->fill_kind == CSS_PAINT_CURRENT;
		if (computed->fill_kind == CSS_PAINT_COLOR)
			style->fill = computed->fill_color;
	}
	if (computed->stroke_url != NULL) {
		svg_ref_from_atom(style->stroke_ref, document, computed->stroke_url);
		style->stroke_none = 0;
		style->stroke_fallback = computed->stroke_kind != CSS_PAINT_NONE;
		style->stroke_current = computed->stroke_kind == CSS_PAINT_CURRENT;
		if (computed->stroke_kind == CSS_PAINT_COLOR)
			style->stroke = computed->stroke_color;
	} else {
		style->stroke_ref[0] = '\0';
		style->stroke_none = computed->stroke_kind == CSS_PAINT_NONE;
		style->stroke_current = computed->stroke_kind == CSS_PAINT_CURRENT;
		if (computed->stroke_kind == CSS_PAINT_COLOR)
			style->stroke = computed->stroke_color;
	}
	style->fill_opacity = computed->fill_opacity;
	style->stroke_opacity = computed->stroke_opacity;
	style->stroke_miterlimit = computed->stroke_miterlimit;
	style->stroke_cap = computed->stroke_linecap;
	style->stroke_join = computed->stroke_linejoin;
	style->rule = computed->fill_rule != 0 ? SVG_EVENODD : SVG_NONZERO;
	style->clip_rule = computed->clip_rule != 0 ? SVG_EVENODD : SVG_NONZERO;
	style->anchor = computed->text_anchor;
	if (computed->dominant_baseline >= 0 && computed->dominant_baseline <= (int)SVG_BASELINE_BOTTOM)
		style->baseline = (enum svg_baseline)computed->dominant_baseline;

	/* The lengths of the stroke: a percentage is of the viewport's normalized diagonal, under the zoom as the lengths are. */
	diagonal = sqrtf((svg_view_width * svg_view_width + svg_view_height * svg_view_height) / 2.0f) * zoom;
	style->stroke_width = css_length_at(&computed->stroke_width, diagonal) / zoom;
	style->dash_offset = css_length_at(&computed->stroke_dashoffset, diagonal) / zoom;
	style->dash_count = 0U;
	if (computed->stroke_dash_count > 0U && computed->stroke_dashes != NULL) {
		dash_limit = computed->stroke_dash_count;
		if (dash_limit > SVG_DASHES_MAX)
			dash_limit = SVG_DASHES_MAX;
		for (dash_index = 0U; dash_index < dash_limit; dash_index++)
			style->dashes[dash_index] = css_length_at(&computed->stroke_dashes[dash_index], diagonal) / zoom;
		style->dash_count = dash_limit;
	}
	if (computed->font_size > 0.0f)
		style->font_size = computed->font_size / zoom;
	if (computed->font_weight > 0)
		style->font_weight = computed->font_weight;
	style->monospace = computed->generic_family == CSS_FAMILY_MONOSPACE;
	style->invisible = computed->visibility != 0;
	style->pointer = computed->pointer_events;
	/* The lengths of its shape: svg_geometry holds the first seven in order, and the width and height follow them. */
	memcpy(style->geometry, computed->svg_geometry, sizeof(computed->svg_geometry));
	style->geometry[SVG_GEOMETRY_WIDTH] = computed->width;
	style->geometry[SVG_GEOMETRY_HEIGHT] = computed->height;
	style->geometry_zoom = zoom;
	style->marker_start[0] = '\0';
	style->marker_mid[0] = '\0';
	style->marker_end[0] = '\0';
	if (computed->marker_start_url != NULL)
		svg_ref_from_atom(style->marker_start, document, computed->marker_start_url);
	if (computed->marker_mid_url != NULL)
		svg_ref_from_atom(style->marker_mid, document, computed->marker_mid_url);
	if (computed->marker_end_url != NULL)
		svg_ref_from_atom(style->marker_end, document, computed->marker_end_url);
	if (computed->display == CSS_DISPLAY_NONE)
		*hidden = 1;
}

/* Folds what an SVG element's drawing takes from its computed style (svg_css_apply and its opacity) into a hash. */
static uint64_t
svg_hash_paint(
	uint64_t hash,
	const struct css_style *computed)
{
	uint32_t optical_none;
	int none;
	int contents;
	int index;

	none = computed->display == CSS_DISPLAY_NONE;
	contents = computed->display == CSS_DISPLAY_CONTENTS;
	hash = svg_hash_bytes(hash, &computed->color, sizeof(computed->color));
	hash = svg_hash_bytes(hash, &computed->fill_color, sizeof(computed->fill_color));
	hash = svg_hash_bytes(hash, &computed->fill_kind, sizeof(computed->fill_kind));
	hash = svg_hash_bytes(hash, &computed->stroke_color, sizeof(computed->stroke_color));
	hash = svg_hash_bytes(hash, &computed->stroke_kind, sizeof(computed->stroke_kind));
	hash = svg_hash_bytes(hash, &computed->fill_url, sizeof(computed->fill_url));
	hash = svg_hash_bytes(hash, &computed->stroke_url, sizeof(computed->stroke_url));
	hash = svg_hash_bytes(hash, &computed->marker_start_url, sizeof(computed->marker_start_url));
	hash = svg_hash_bytes(hash, &computed->marker_mid_url, sizeof(computed->marker_mid_url));
	hash = svg_hash_bytes(hash, &computed->marker_end_url, sizeof(computed->marker_end_url));
	hash = svg_hash_bytes(hash, &computed->clip_url, sizeof(computed->clip_url));
	hash = svg_hash_shape(hash, computed->clip_shape);
	hash = svg_hash_bytes(hash, &computed->mask_image, sizeof(computed->mask_image));
	hash = svg_hash_bytes(hash, &computed->fill_opacity, sizeof(computed->fill_opacity));
	hash = svg_hash_bytes(hash, &computed->stroke_opacity, sizeof(computed->stroke_opacity));
	hash = svg_hash_bytes(hash, &computed->stroke_width, sizeof(computed->stroke_width));
	hash = svg_hash_bytes(hash, &computed->stroke_miterlimit, sizeof(computed->stroke_miterlimit));
	hash = svg_hash_bytes(hash, &computed->stroke_dashoffset, sizeof(computed->stroke_dashoffset));
	hash = svg_hash_bytes(hash, &computed->stroke_dash_count, sizeof(computed->stroke_dash_count));
	if (computed->stroke_dash_count > 0U && computed->stroke_dashes != NULL)
		hash = svg_hash_bytes(hash, computed->stroke_dashes, (size_t)computed->stroke_dash_count * sizeof(*computed->stroke_dashes));
	hash = svg_hash_bytes(hash, &computed->stroke_linecap, sizeof(computed->stroke_linecap));
	hash = svg_hash_bytes(hash, &computed->stroke_linejoin, sizeof(computed->stroke_linejoin));
	hash = svg_hash_bytes(hash, &computed->fill_rule, sizeof(computed->fill_rule));
	hash = svg_hash_bytes(hash, &computed->clip_rule, sizeof(computed->clip_rule));
	hash = svg_hash_bytes(hash, &computed->mask_type, sizeof(computed->mask_type));
	hash = svg_hash_bytes(hash, &computed->text_anchor, sizeof(computed->text_anchor));
	hash = svg_hash_bytes(hash, &computed->dominant_baseline, sizeof(computed->dominant_baseline));
	hash = svg_hash_bytes(hash, &computed->opacity, sizeof(computed->opacity));
	hash = svg_hash_bytes(hash, &computed->mix_blend_mode, sizeof(computed->mix_blend_mode));
	hash = svg_hash_bytes(hash, &computed->isolation, sizeof(computed->isolation));
	hash = svg_hash_bytes(hash, &computed->font_size, sizeof(computed->font_size));
	hash = svg_hash_bytes(hash, &computed->font_weight, sizeof(computed->font_weight));
	hash = svg_hash_bytes(hash, &computed->generic_family, sizeof(computed->generic_family));
	hash = svg_hash_bytes(hash, &computed->font_italic, sizeof(computed->font_italic));
	hash = svg_hash_bytes(hash, &computed->font_adjust_metric, sizeof(computed->font_adjust_metric));
	hash = svg_hash_bytes(hash, &computed->font_adjust, sizeof(computed->font_adjust));
	hash = svg_hash_bytes(hash, &computed->family_count, sizeof(computed->family_count));
	hash = svg_hash_bytes(hash, &computed->family_generics, sizeof(computed->family_generics));
	hash = svg_hash_bytes(hash, computed->font_palettes, sizeof(computed->font_palettes));
	hash = svg_hash_bytes(hash, &computed->font_stretch, sizeof(computed->font_stretch));
	optical_none = computed->font_non_shorthand & CSS_FONT_OPTICAL_NONE;
	hash = svg_hash_bytes(hash, &optical_none, sizeof(optical_none));
	hash = svg_hash_string(hash, computed->font_variation_settings);
	for (index = 0; index < computed->family_count; index++)
		hash = svg_hash_string(hash, computed->families[index]);
	hash = svg_hash_bytes(hash, &computed->visibility, sizeof(computed->visibility));
	hash = svg_hash_bytes(hash, &computed->stop_color, sizeof(computed->stop_color));
	hash = svg_hash_bytes(hash, &computed->stop_opacity, sizeof(computed->stop_opacity));

	/* The filter functions, each by what it is (a url by its text), and what a filter's flood takes. */
	hash = svg_hash_bytes(hash, &computed->filter_count, sizeof(computed->filter_count));
	for (index = 0; index < computed->filter_count; index++) {
		hash = svg_hash_bytes(hash, &computed->filters[index].kind, sizeof(computed->filters[index].kind));
		hash = svg_hash_bytes(hash, &computed->filters[index].amount, sizeof(computed->filters[index].amount));
		hash = svg_hash_bytes(hash, &computed->filters[index].dx, sizeof(computed->filters[index].dx));
		hash = svg_hash_bytes(hash, &computed->filters[index].dy, sizeof(computed->filters[index].dy));
		hash = svg_hash_bytes(hash, &computed->filters[index].blur, sizeof(computed->filters[index].blur));
		hash = svg_hash_bytes(hash, &computed->filters[index].color, sizeof(computed->filters[index].color));
		hash = svg_hash_string(hash, computed->filters[index].url);
	}

	/* The flood colors of a filter's primitives. */
	hash = svg_hash_bytes(hash, &computed->flood_color, sizeof(computed->flood_color));
	hash = svg_hash_bytes(hash, &computed->flood_opacity, sizeof(computed->flood_opacity));

	/* Where a shape is placed and how large it is. */
	hash = svg_hash_bytes(hash, computed->svg_geometry, sizeof(computed->svg_geometry));
	hash = svg_hash_bytes(hash, &computed->width, sizeof(computed->width));
	hash = svg_hash_bytes(hash, &computed->height, sizeof(computed->height));

	/* The transform, by what its functions and properties are. */
	hash = svg_hash_bytes(hash, &computed->transform_op_count, sizeof(computed->transform_op_count));
	if (computed->transform_op_count > 0)
		hash = svg_hash_bytes(hash, computed->transform_ops, (size_t)computed->transform_op_count * sizeof(*computed->transform_ops));
	hash = svg_hash_bytes(hash, &computed->transform_own, sizeof(computed->transform_own));
	hash = svg_hash_bytes(hash, computed->translate_own, sizeof(computed->translate_own));
	hash = svg_hash_bytes(hash, computed->rotate_own, sizeof(computed->rotate_own));
	hash = svg_hash_bytes(hash, computed->scale_own, sizeof(computed->scale_own));
	hash = svg_hash_bytes(hash, computed->transform_origin, sizeof(computed->transform_origin));
	hash = svg_hash_bytes(hash, &computed->transform_box, sizeof(computed->transform_box));
	hash = svg_hash_bytes(hash, &contents, sizeof(contents));
	return svg_hash_bytes(hash, &none, sizeof(none));
}

/*
 * Works out a digest of what the page's style gives the SVG elements (the computed values drawn; what its picture
 * depends on besides the svg's own markup and paint); 0 when the picture has none or no engine.
 * The digest follows the values drawn (colors, sizes, the gradients' own
 * content), never an address, so a style that changed gives another digest.
 * kept is set when every style it folded was one the engine keeps, or a
 * use's copy of an element whose style it keeps current (svg_css_of; the
 * digest then stays while the engine's css_engine_svg_epoch and the markup do).
 * has_text is set when the picture has a <text>, which is drawn with the fonts.
 *
 * The elements outside the svg that the picture names by id (a gradient, a
 * pattern, a filter, a mask, a clip path, a marker or a use's target) are
 * folded in too, their markup and styles, so their change gives another
 * digest; names is set to PAGE_SVG_NAMES_* of what was named.
 */
uint64_t
page_svg_style_digest(
	const struct dom_element *svg,
	const struct page_svg_paint *paint,
	int *kept,
	int *has_text,
	int *names)
{
	struct svg_run run;
	struct css_style *scratch;
	uint64_t hash;
	int nothing;
	int has_defs;
	int found;

	*kept = 0;
	*has_text = 0;
	*names = 0;
	/* Without an engine and the root's style, nothing inside is styled. */
	if (paint == NULL || paint->css == NULL || paint->style == NULL)
		return 0;

	/* A picture that draws nothing only resolves styles for referenceable mask, clipPath, gradient, or pattern definitions. */
	nothing = svg_draws_nothing(svg);
	if (nothing) {
		has_defs = svg_has_paint_defs(svg->node.first_child, 0);
		if (!has_defs) {
			*kept = 1;
			return 0;
		}
	}

	/* Sets up the traversal context and scratch styles. */
	memset(&run, 0, sizeof(run));
	run.page = paint->page;
	run.css = paint->css;
	run.root_style = paint->style;
	run.root = svg;
	run.counted = &svg->node;
	scratch = malloc(2U * sizeof(*scratch));
	if (scratch == NULL)
		return 0;
	run.scratch = scratch;

	/* The FNV-1a offset basis, then every element's values. */
	hash = 14695981039346656037ULL;
	if (nothing) {
		(void)svg_digest_defs_walk(&run, svg->node.first_child, run.root_style, scratch, &hash, 0);
		free(scratch);
		*kept = !run.computed;
		*has_text = 0;

		/* The root picture itself draws nothing, so its digest stays 0. */
		return 0;
	}
	/* The ids are gathered from the svg's own style, then each element's. */
	run.naming = 1;
	svg_digest_names(&run, svg, run.root_style, scratch, &hash, 0);
	found = svg_digest_walk(&run, svg->node.first_child, run.root_style, scratch, &hash, 0);
	free(scratch);
	*kept = !run.computed;
	*has_text = run.has_text;
	*names = run.names;
	if (!found && run.names == 0)
		return 0;

	/* A picture with text is drawn again when the fonts it may pick from change. */
	if (run.has_text)
		hash = svg_hash_bytes(hash, &paint->font_serial, sizeof(paint->font_serial));

	/* Succeeded: a digest that is never 0. */
	return hash | 1U;
}

/*
 * Works out a digest of what a definition a box draws (a <mask>) draws: its
 * markup, the computed styles of it and of its content, and what they name by
 * id, folded as page_svg_style_digest folds what a picture names, and the
 * viewport of the svg that holds it.  owner is
 * the box's element and paint holds its style and engine, as the drawing has
 * them (page_svg_mask).  0 when there is no engine.  has_text and names are
 * set as page_svg_style_digest sets them.
 */
uint64_t
page_svg_definition_digest(
	const struct dom_element *definition,
	const struct dom_element *owner,
	const struct page_svg_paint *paint,
	int *has_text,
	int *names)
{
	struct svg_run run;
	struct css_style *scratch;
	struct css_style *copy;
	const struct css_style *block;
	const struct css_style *kept;
	float view[2];
	uint64_t hash;

	*has_text = 0;
	*names = 0;
	if (paint == NULL || paint->css == NULL || paint->style == NULL || owner == NULL)
		return 0;

	/* The traversal context: only the definition's own markup is folded before its names are followed. */
	memset(&run, 0, sizeof(run));
	run.page = paint->page;
	run.css = paint->css;
	run.root_style = paint->style;
	run.root = owner;
	run.counted = &definition->node;
	run.naming = 1;
	scratch = malloc(2U * sizeof(*scratch));
	if (scratch == NULL)
		return 0;
	run.scratch = scratch;

	/* The markup, then the definition's style and what it names, then its content's. */
	hash = svg_hash_markup(14695981039346656037ULL, &definition->node, 0);

	/* The viewport its content's percentages are of, which the viewBox or size of the svg that holds it gives. */
	view[0] = 0.0f;
	view[1] = 0.0f;
	svg_clip_viewport(definition, &view[0], &view[1]);
	hash = svg_hash_bytes(hash, view, sizeof(view));
	copy = NULL;
	block = svg_css_of(&run, definition, NULL, &copy, &kept);
	if (block != NULL)
		hash = svg_hash_paint(hash, block);
	svg_digest_names(&run, definition, block, scratch, &hash, 0);
	(void)svg_digest_walk(&run, definition->node.first_child, kept, scratch, &hash, 0);
	free(copy);
	free(scratch);

	/* Text is drawn again when the fonts it may pick from change. */
	if (run.has_text)
		hash = svg_hash_bytes(hash, &paint->font_serial, sizeof(paint->font_serial));
	*has_text = run.has_text;
	*names = run.names;

	/* Succeeded: a digest that is never 0. */
	return hash | 1U;
}

/*
 * Works out a digest of the svg's markup: the names and attributes of the
 * element and of every node below it, and the characters of their text, so a
 * script's change of any of them gives another digest.  Elements nested
 * deeper than the picture is drawn are left out.  So are the svg's own class
 * (what it styles is in the page's style, page_svg_style_digest's) and what
 * its style attribute gives its box alone, which move or fade the picture as
 * it was drawn.
 */
uint64_t
page_svg_markup_digest(
	const struct dom_element *svg)
{
	const struct dom_node *child;
	uint64_t hash;
	size_t index;
	int same;

	/* The FNV-1a offset basis, then the svg's own attributes (its name never changes). */
	hash = 14695981039346656037ULL;
	for (index = 0; index < svg->attribute_count; index++) {
		same = svg_same_name(svg->attributes[index].name, "class");
		if (same)
			continue;

		/* The style attribute's declarations in effect, but for its box's. */
		same = svg_same_name(svg->attributes[index].name, "style");
		if (same) {
			hash = svg_hash_root_style(hash, dom_element_style_text(svg));
			continue;
		}

		/* Any other is folded whole. */
		hash = svg_hash_bytes(hash, &svg->attributes[index].ns, sizeof(svg->attributes[index].ns));
		hash = svg_hash_string(hash, svg->attributes[index].name);
		hash = svg_hash_string(hash, svg->attributes[index].value);
	}

	/* The end of them, then the nodes below it. */
	hash = svg_hash_bytes(hash, "a", 1);
	for (child = svg->node.first_child; child != NULL; child = child->next)
		hash = svg_hash_markup(hash, child, 1);

	/* Succeeded: the digest. */
	return hash;
}

/*
 * Tells whether the svg's picture may name elements by id: an attribute of
 * it or of an element below it is a reference (an href of #id) or has a
 * url(#id) in it.  The element named may be outside the svg, so its change
 * is not one of the svg's markup.  Of an svg that draws nothing only its own
 * attributes count: what the elements inside name is drawn by none of them.
 * A picture styled by no engine is drawn again by this; one with an engine
 * has what it names in its style digest.
 */
int
page_svg_has_references(
	const struct dom_element *svg)
{
	if (svg_draws_nothing(svg))
		return svg_references_of(svg);
	return svg_references_below(&svg->node, 0);
}

/* Tells whether an attribute's value names an element by id: #id when it is a reference, or a url(#id) in it. */
static int
svg_value_references(
	const struct vm_string *value,
	int reference)
{
	size_t index;
	size_t at;
	uint16_t unit;

	if (value == NULL)
		return 0;
	if (reference && value->length > 1U && vm_string_at(value, 0) == '#')
		return 1;

	/* A reference to an element of another document (url#id), which the page draws once that document comes. */
	if (reference) {
		for (index = 1; index + 1U < value->length; index++) {
			if (vm_string_at(value, index) == '#')
				return 1;
		}
	}
	for (index = 0; index + 4U < value->length; index++) {
		if ((vm_string_at(value, index) | 0x20U) != 'u' || (vm_string_at(value, index + 1U) | 0x20U) != 'r' ||
		    (vm_string_at(value, index + 2U) | 0x20U) != 'l' || vm_string_at(value, index + 3U) != '(')
			continue;
		for (at = index + 4U; at < value->length; at++) {
			unit = vm_string_at(value, at);
			if (unit != ' ' && unit != '\'' && unit != '"')
				break;
		}
		if (at < value->length && vm_string_at(value, at) == '#')
			return 1;
	}
	return 0;
}

/* Tells whether an element has an attribute that names an element by id. */
static int
svg_references_of(
	const struct dom_element *element)
{
	size_t index;
	int picture;
	int referring;
	int href;

	/* An <image>'s href names a picture, which is drawn once it comes. */
	picture = element->ns == DOM_NS_SVG && element->tag == DOM_TAG_IMAGE;
	for (index = 0; index < element->attribute_count; index++) {
		href = svg_same_name(element->attributes[index].name, "href");
		if (href && picture)
			return 1;
		referring = svg_value_references(element->attributes[index].value, href);
		if (referring)
			return 1;
	}
	return 0;
}

/* Tells whether a node or one below it (no deeper than the picture is drawn) has an attribute that names an element by id. */
static int
svg_references_below(
	const struct dom_node *node,
	int depth)
{
	const struct dom_node *child;

	if (node->type != DOM_ELEMENT || depth > SVG_DEPTH)
		return 0;
	if (svg_references_of((const struct dom_element *)node))
		return 1;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (svg_references_below(child, depth + 1))
			return 1;
	}
	return 0;
}

/*
 * Folds the declarations of an svg's own style attribute into the hash, but
 * for the ones of its box alone (svg_box_properties): what draws its picture
 * reads the others from the attribute's text (svg_style_read).
 */
static uint64_t
svg_hash_root_style(
	uint64_t hash,
	const struct vm_string *value)
{
	struct wb_buffer buffer;
	const char *text;
	const char *odd;
	size_t length;
	size_t name;
	size_t index;
	int error;
	int differs;

	/* The text; one with a string, a comment or an escape in it, where a semicolon may end nothing, is folded whole. */
	wb_buffer_init(&buffer);
	error = EINVAL;
	if (value != NULL)
		error = vm_string_to_utf8(value, &buffer);
	text = wb_buffer_string(&buffer);
	odd = strpbrk(text, "\"'\\/");
	if (error != 0 || odd != NULL) {
		wb_buffer_release(&buffer);
		return svg_hash_string(hash, value);
	}

	/* Each declaration, by the name before its colon. */
	text += strspn(text, " \t\n\f\r;");
	while (*text != '\0') {
		length = strcspn(text, ";");
		name = strcspn(text, ": \t\n\f\r;");
		differs = 1;
		for (index = 0; index < sizeof(svg_box_properties) / sizeof(svg_box_properties[0]) && differs != 0; index++) {
			differs = strncmp(text, svg_box_properties[index], name);
			if (differs == 0 && svg_box_properties[index][name] != '\0')
				differs = 1;
		}

		/* One the picture may be drawn of. */
		if (differs != 0) {
			hash = svg_hash_bytes(hash, &length, sizeof(length));
			hash = svg_hash_bytes(hash, text, length);
		}

		/* The next one. */
		text += length;
		text += strspn(text, " \t\n\f\r;");
	}
	wb_buffer_release(&buffer);

	/* Succeeded: the declarations are folded. */
	return hash;
}

/* Folds a string's length and characters into the hash (a missing one as a length that no string has). */
static uint64_t
svg_hash_string(
	uint64_t hash,
	const struct vm_string *string)
{
	uint32_t length;

	if (string == NULL) {
		length = UINT32_MAX;
		return svg_hash_bytes(hash, &length, sizeof(length));
	}
	length = string->length;
	hash = svg_hash_bytes(hash, &length, sizeof(length));
	if ((string->flags & VM_STRING_WIDE) != 0U)
		return svg_hash_bytes(hash, vm_string_units(string), (size_t)length * sizeof(uint16_t));
	return svg_hash_bytes(hash, vm_string_latin1(string), length);
}

/* Folds a node, its attributes or characters, and the nodes below it into the hash. */
static uint64_t
svg_hash_markup(
	uint64_t hash,
	const struct dom_node *node,
	int depth)
{
	const struct dom_element *element;
	const struct dom_character_data *data;
	const struct dom_node *child;
	const struct vm_string *value;
	size_t index;
	int type;
	int styled;

	/* The kind of node; a comment is never drawn. */
	type = (int)node->type;
	if (type == DOM_COMMENT)
		return hash;
	hash = svg_hash_bytes(hash, &type, sizeof(type));

	/* The characters of text. */
	if (dom_is_character_data(node)) {
		data = (const struct dom_character_data *)node;
		hash = svg_hash_bytes(hash, &data->data.length, sizeof(data->data.length));
		return svg_hash_bytes(hash, data->data.data, data->data.length * sizeof(uint16_t));
	}
	if (type != DOM_ELEMENT)
		return hash;

	/* An element's name and attributes, then its children (the end of the list marked). */
	element = (const struct dom_element *)node;
	hash = svg_hash_bytes(hash, &element->ns, sizeof(element->ns));
	hash = svg_hash_string(hash, element->local_name);
	hash = svg_hash_bytes(hash, &element->attribute_count, sizeof(element->attribute_count));
	for (index = 0; index < element->attribute_count; index++) {
		hash = svg_hash_bytes(hash, &element->attributes[index].ns, sizeof(element->attributes[index].ns));
		hash = svg_hash_string(hash, element->attributes[index].name);

		/* The style attribute draws by the declarations in effect, which a policy may keep apart from its text. */
		value = element->attributes[index].value;
		styled = 0;
		if (element->attributes[index].ns == DOM_NS_NONE)
			styled = svg_same_name(element->attributes[index].name, "style");
		if (styled)
			value = dom_element_style_text(element);
		hash = svg_hash_string(hash, value);
	}
	if (depth > SVG_DEPTH)
		return hash;
	for (child = node->first_child; child != NULL; child = child->next)
		hash = svg_hash_markup(hash, child, depth + 1);
	return svg_hash_bytes(hash, "e", 1);
}

/* Folds bytes into an FNV-1a hash. */
static uint64_t
svg_hash_bytes(
	uint64_t hash,
	const void *data,
	size_t length)
{
	const unsigned char *bytes;
	size_t index;

	bytes = data;
	for (index = 0; index < length; index++) {
		hash ^= (uint64_t)bytes[index];
		hash *= 1099511628211ULL;
	}
	return hash;
}

/*
 * Hashes a basic shape by what it says (a transition's shapes are shared values a sweep frees, so that another may later be
 * where one was): its fields but where its parts are, and the parts.
 */
static uint64_t
svg_hash_shape(
	uint64_t hash,
	const struct css_shape *shape)
{
	struct css_shape fields;

	if (shape == NULL)
		return svg_hash_bytes(hash, &shape, sizeof(shape));
	memcpy(&fields, shape, sizeof(fields));
	fields.points = NULL;
	fields.commands = NULL;
	fields.path_data = NULL;
	hash = svg_hash_bytes(hash, &fields, sizeof(fields));
	if (shape->point_count != 0U)
		hash = svg_hash_bytes(hash, shape->points, (size_t)shape->point_count * sizeof(*shape->points));
	if (shape->command_count != 0U)
		hash = svg_hash_bytes(hash, shape->commands, (size_t)shape->command_count * sizeof(*shape->commands));
	if (shape->path_data != NULL)
		hash = svg_hash_bytes(hash, shape->path_data, strlen(shape->path_data));
	return hash;
}

/* Tells whether an SVG element is a referenceable mask, clipPath, gradient, or pattern definition. */
static int
svg_is_paint_def(
	const struct dom_element *element)
{
	struct wb_buffer buffer;
	const char *id;
	int match;
	int has_id;

	/* Only SVG definition containers whose children may be styled or animated qualify. */
	if (element->ns != DOM_NS_SVG)
		return 0;
	match = 0;
	if (svg_name_is(element, "mask"))
		match = 1;
	else if (svg_name_is(element, "clipPath"))
		match = 1;
	else if (svg_name_is(element, "linearGradient"))
		match = 1;
	else if (svg_name_is(element, "radialGradient"))
		match = 1;
	else if (svg_name_is(element, "marker"))
		match = 1;
	else if (svg_name_is(element, "pattern"))
		match = 1;
	else if (svg_name_is(element, "filter"))
		match = 1;
	if (!match)
		return 0;

	/* Only definitions with a non-empty id can be referenced by url(#id) or href. */
	wb_buffer_init(&buffer);
	id = svg_attribute(element, "id", &buffer);
	has_id = 0;
	if (id != NULL && id[0] != '\0')
		has_id = 1;
	wb_buffer_release(&buffer);

	/* Reports whether the element is a referenceable paint definition. */
	return has_id;
}

/* Tells whether a sibling list or any nested <defs> contains a referenceable paint definition. */
static int
svg_has_paint_defs(
	const struct dom_node *first,
	int depth)
{
	const struct dom_node *child;
	const struct dom_element *element;
	int is_def;
	int found;

	/* Stops once the SVG nesting limit is reached. */
	if (depth > SVG_DEPTH)
		return 0;

	/* Scans direct children and recurses only into <defs>, skipping <symbol> subtrees. */
	for (child = first; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)child;
		if (element->ns != DOM_NS_SVG)
			continue;
		is_def = svg_is_paint_def(element);
		if (is_def)
			return 1;
		if (svg_name_is(element, "defs")) {
			found = svg_has_paint_defs(child->first_child, depth + 1);
			if (found)
				return 1;
		}
	}

	/* No referenceable mask, clipPath, gradient, or pattern was found. */
	return 0;
}

/* Keeps computed styles only for referenceable paint definitions and their <defs> ancestors inside a non-drawing svg. */
static int
svg_digest_defs_walk(
	struct svg_run *run,
	struct dom_node *first,
	const struct css_style *parent,
	struct css_style *scratch,
	uint64_t *hash,
	int depth)
{
	struct dom_node *child;
	struct dom_element *element;
	const struct css_style *block;
	const struct css_style *kept;
	struct css_style *copy;
	int is_def;
	int has_defs;
	int found;

	/* Stops once the SVG nesting limit is reached. */
	if (depth > SVG_DEPTH)
		return 0;

	/* Styles only <defs> leading to paint definitions and the paint definitions themselves. */
	found = 0;
	for (child = first; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)child;
		if (element->ns != DOM_NS_SVG)
			continue;
		is_def = svg_is_paint_def(element);
		if (is_def) {
			if (!svg_visit(run))
				break;
			copy = NULL;
			block = svg_css_of(run, element, parent, &copy, &kept);
			if (block != NULL) {
				*hash = svg_hash_paint(*hash, block);
				found = 1;
			}
			if (block == NULL || block->display != CSS_DISPLAY_NONE) {
				if (svg_digest_walk(run, child->first_child, kept, scratch, hash, depth + 1))
					found = 1;
			}
			free(copy);
			continue;
		}
		if (svg_name_is(element, "defs")) {
			has_defs = svg_has_paint_defs(child->first_child, depth + 1);
			if (!has_defs)
				continue;
			if (!svg_visit(run))
				break;
			copy = NULL;
			block = svg_css_of(run, element, parent, &copy, &kept);
			if (block != NULL) {
				*hash = svg_hash_paint(*hash, block);
				found = 1;
			}
			if (block == NULL || block->display != CSS_DISPLAY_NONE) {
				if (svg_digest_defs_walk(run, child->first_child, kept, scratch, hash, depth + 1))
					found = 1;
			}
			free(copy);
		}
	}

	/* Reports whether any paint definition style was resolved. */
	return found;
}

/*
 * Folds what the SVG elements among the nodes from first on (and below them)
 * take from their computed styles, their parent's the one given, and every
 * into the hash; 1 when there is one.
 */
static int
svg_digest_walk(
	struct svg_run *run,
	struct dom_node *first,
	const struct css_style *parent,
	struct css_style *scratch,
	uint64_t *hash,
	int depth)
{
	struct dom_node *child;
	const struct css_style *block;
	const struct css_style *kept;
	struct css_style *copy;
	int found;

	/* Nested too deep, or past the visits a picture may make, is left out. */
	if (depth > SVG_DEPTH)
		return 0;
	found = 0;
	for (child = first; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT || ((struct dom_element *)child)->ns != DOM_NS_SVG)
			continue;
		if (!svg_visit(run))
			break;

		/* The element's own. */
		if (svg_name_is((struct dom_element *)child, "text"))
			run->has_text = 1;
		copy = NULL;
		block = svg_css_of(run, (struct dom_element *)child, parent, &copy, &kept);
		if (block != NULL) {
			*hash = svg_hash_paint(*hash, block);
			found = 1;
		}
		svg_digest_names(run, (struct dom_element *)child, block, scratch, hash, depth);

		/* A use: the copy it draws of the element it names, styled from the use's style. */
		if (svg_name_is((struct dom_element *)child, "use") && (kept != NULL || run->naming) &&
		    svg_digest_use(run, (struct dom_element *)child, kept, scratch, hash, depth))
			found = 1;

		/* Any other element: what is below it. */
		if (svg_digest_walk(run, child->first_child, kept, scratch, hash, depth + 1))
			found = 1;
		free(copy);
	}
	return found;
}

/*
 * Folds into the hash the styles of the copy a <use> draws of the element it
 * names (svg_draw_use): they inherit from the use's style, which the
 * element's own styles do not follow.  Tells whether any was folded.
 */
static int
svg_digest_use(
	struct svg_run *run,
	const struct dom_element *use,
	const struct css_style *style,
	struct css_style *scratch,
	uint64_t *hash,
	int depth)
{
	const struct dom_element *target;
	const struct css_style *block;
	const struct css_style *kept;
	struct css_style *copy;
	struct wb_buffer buffer;
	const char *text;
	const char *mark;
	int counted;
	int circular;
	int found;

	/* The target, as svg_draw_use finds it. */
	target = svg_use_target(run, use, depth);

	/* What the use names outside the picture: nothing found yet, an element elsewhere, or one of another document. */
	if (run->naming) {
		wb_buffer_init(&buffer);
		text = svg_href(use, &buffer);
		mark = text != NULL ? strchr(text, '#') : NULL;
		if (mark != NULL && mark != text)
			run->names |= PAGE_SVG_NAMES_OUTSIDE | PAGE_SVG_NAMES_PICTURE;
		wb_buffer_release(&buffer);
		if (target == NULL) {
			/* An HTML element may have the id first, and its going moves nothing a digest is kept under. */
			run->computed = 1;
			run->names |= PAGE_SVG_NAMES_OUTSIDE;
			*hash = svg_hash_bytes(*hash, "", 1);
		} else {
			counted = svg_digest_counted(run, target);
			if (counted) {
				run->names |= PAGE_SVG_NAMES_INSIDE;
			} else {
				run->names |= PAGE_SVG_NAMES_OUTSIDE;

				/* One being drawn is folded already: many uses inside it would fold it each time. */
				circular = svg_use_circular(run, use, target);
				if (!circular)
					*hash = svg_hash_markup(*hash, &target->node, 0);
			}
		}
	}
	if (target == NULL)
		return 0;
	if (run->use_count >= SVG_USE_DEPTH || svg_use_circular(run, use, target))
		return 0;

	/* The target's copy and what is below it. */
	if (svg_name_is(target, "text"))
		run->has_text = 1;
	run->uses[run->use_count] = use;
	run->targets[run->use_count] = target;
	run->use_count++;
	found = 0;
	copy = NULL;
	block = svg_css_of(run, target, style, &copy, &kept);
	if (block != NULL) {
		*hash = svg_hash_paint(*hash, block);
		found = 1;
	}
	svg_digest_names(run, target, block, scratch, hash, depth);
	if (kept != NULL && svg_digest_walk(run, target->node.first_child, kept, scratch, hash, depth + 1))
		found = 1;
	free(copy);
	run->use_count--;
	return found;
}

/*
 * Folds into the hash what one SVG element of the picture names by id: the
 * urls of its computed style (block; NULL when it has none) and the href of
 * a gradient, a pattern or a textPath (a use's href is svg_digest_use's).
 */
static void
svg_digest_names(
	struct svg_run *run,
	const struct dom_element *element,
	const struct css_style *block,
	struct css_style *scratch,
	uint64_t *hash,
	int depth)
{
	char ids[SVG_NAMES_URLS + CSS_FILTERS][SVG_REF_MAX];
	const struct vm_string *urls[SVG_NAMES_URLS + CSS_FILTERS];
	struct wb_buffer buffer;
	const char *text;
	int count;
	int index;
	int filters;
	int other;
	int linked;
	int referring;
	int decoded;

	/* Only the digest that gathers names looks. */
	if (!run->naming)
		return;

	/* An <image> draws a picture, which may come later. */
	if (svg_name_is(element, "image"))
		run->names |= PAGE_SVG_NAMES_PICTURE;

	/* The urls of the computed style, as text before anything else is styled (the style may be in the scratch). */
	count = 0;
	if (block != NULL) {
		urls[0] = block->fill_url;
		urls[1] = block->stroke_url;
		urls[2] = block->marker_start_url;
		urls[3] = block->marker_mid_url;
		urls[4] = block->marker_end_url;
		urls[5] = block->clip_url;
		urls[6] = block->mask_image;
		filters = 0;
		if (block->filters != NULL)
			filters = block->filter_count < CSS_FILTERS ? block->filter_count : CSS_FILTERS;
		for (index = 0; index < filters; index++)
			urls[SVG_NAMES_URLS + index] = block->filters[index].url;
		for (index = 0; index < SVG_NAMES_URLS + filters; index++) {
			if (urls[index] == NULL)
				continue;

			/*
			 * One the short form does not hold (too long, or of no element of the document) is left as
			 * a space; the drawing of a clip path, a mask or a filter may still find it, so it is not followed.
			 */
			svg_ref_from_atom(ids[count], element->node.document, urls[index]);
			other = strcmp(ids[count], " ");
			if (other != 0 && ids[count][0] != '\0')
				count++;
			else
				svg_digest_unfollowed(run, element, hash);
		}
	}
	for (index = 0; index < count; index++)
		svg_digest_named(run, element, ids[index], scratch, hash, depth);

	/* The template a gradient or a pattern takes from, and the path a textPath follows. */
	linked = svg_name_is(element, "linearGradient") || svg_name_is(element, "radialGradient") ||
	    svg_name_is(element, "pattern") || svg_name_is(element, "textPath");
	if (linked) {
		wb_buffer_init(&buffer);
		text = svg_href(element, &buffer);
		if (text != NULL && text[0] == '#' && text[1] != '\0') {
			decoded = svg_ref_decode(ids[0], SVG_REF_MAX, text + 1, strlen(text + 1), 0);
			if (decoded)
				svg_digest_named(run, element, ids[0], scratch, hash, depth);
			else
				svg_digest_unfollowed(run, element, hash);
		}
		wb_buffer_release(&buffer);
	}

	/* One with no computed style tells nothing of its urls: its attributes' references are not followed. */
	if (block == NULL) {
		referring = svg_references_of(element);
		if (referring)
			svg_digest_unfollowed(run, element, hash);
	}
}

/*
 * Folds into the hash the element an id names, found as the drawing finds it:
 * under the outermost element of the naming element's tree.  One inside the
 * subtree the digest already has is left to it; one outside is folded with
 * its markup, its computed style and its content's, and what they name.
 */
static void
svg_digest_named(
	struct svg_run *run,
	const struct dom_element *element,
	const char *id,
	struct css_style *scratch,
	uint64_t *hash,
	int depth)
{
	const struct dom_node *top;
	const struct dom_element *target;
	const struct css_style *block;
	const struct css_style *kept;
	struct css_style *copy;
	int counted;
	int styled;
	int index;

	/* The element of that id. */
	top = &element->node;
	while (top->parent != NULL && top->parent->type == DOM_ELEMENT)
		top = top->parent;
	target = svg_find_id(top, id, 0);

	/* None yet: the id is folded, so the element's coming changes the digest. */
	if (target == NULL || target->ns != DOM_NS_SVG) {
		/* An HTML element may have the id first, and its going moves nothing a digest is kept under. */
		run->computed = 1;
		run->names |= PAGE_SVG_NAMES_OUTSIDE;
		*hash = svg_hash_bytes(*hash, id, strlen(id) + 1U);
		return;
	}

	/* One whose markup and style the digest already folds. */
	counted = svg_digest_counted(run, target);
	if (counted) {
		run->names |= PAGE_SVG_NAMES_INSIDE;
		return;
	}

	/* One folded before is told by its place in the list (this also ends elements naming each other). */
	run->names |= PAGE_SVG_NAMES_OUTSIDE;
	for (index = 0; index < run->named_count; index++) {
		if (run->named[index] == target) {
			*hash = svg_hash_bytes(*hash, &index, sizeof(index));
			return;
		}
	}
	if (run->named_count >= SVG_NAMED_MAX || depth > SVG_DEPTH) {
		svg_digest_unfollowed(run, element, hash);
		return;
	}
	run->named[run->named_count] = target;
	run->named_count++;

	/* Its markup, then its style and content where they stand, not as a part of a use's copy. */
	*hash = svg_hash_markup(*hash, &target->node, 0);
	styled = run->use_styled;
	run->use_styled = run->use_count;
	copy = NULL;
	block = svg_css_of(run, target, NULL, &copy, &kept);
	if (block != NULL)
		*hash = svg_hash_paint(*hash, block);
	svg_digest_names(run, target, block, scratch, hash, depth + 1);
	(void)svg_digest_walk(run, target->node.first_child, kept, scratch, hash, depth + 1);
	run->use_styled = styled;
	free(copy);
}

/* A reference the digest does not follow: the digest then changes whenever the document's count of changes references can see does. */
static void
svg_digest_unfollowed(
	struct svg_run *run,
	const struct dom_element *element,
	uint64_t *hash)
{
	uint32_t generation;

	/* The digest is worked out each time, and folds the count. */
	run->names |= PAGE_SVG_NAMES_OUTSIDE;
	run->computed = 1;
	generation = element->node.document->svg_reference_generation;
	*hash = svg_hash_bytes(*hash, &generation, sizeof(generation));
}

/* Tells whether an element is in the subtree whose markup the digest has already. */
static int
svg_digest_counted(
	const struct svg_run *run,
	const struct dom_element *element)
{
	const struct dom_node *up;

	for (up = &element->node; up != NULL; up = up->parent) {
		if (up == run->counted)
			return 1;
	}
	return 0;
}

/*
 * Parses the bytes of an SVG document into a new document of the page's
 * heap, which a root of the heap at *root keeps (the slot stays where it is
 * until the caller removes the root; *root is NULL when this fails).
 *
 * Returns 0, ENOTSUP for bytes that are not SVG, or an errno value.
 */
int
page_svg_parse(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	struct vm_cell **root)
{
	struct dom_document *document;
	struct xml_document *model;
	struct xml_error failure;
	struct wb_units units;
	size_t start;
	size_t scan;
	int has_plain;
	int has_prefixed;
	int error;

	*root = NULL;

	/* The text must hold an <svg> or prefixed <p:svg> start tag near its start (after a BOM, whitespace, an XML declaration or comments). */
	start = 0;
	if (length >= 3U && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU)
		start = 3U;
	if (length - start < 5U)
		return ENOTSUP;
	scan = length - start < 2048U ? length - start : 2048U;
	has_plain = wb_memmem(bytes + start, scan, "<svg", 4) != NULL;
	has_prefixed = wb_memmem(bytes + start, scan, ":svg", 4) != NULL;
	if (!has_plain && !has_prefixed)
		return ENOTSUP;

	/* An SVG image is an XML document, so XML namespaces and element prefixes resolve first. */
	model = NULL;
	if (xml_document_parse(&model, bytes, length, &failure) == 0) {
		document = NULL;
		error = xml_document_project(page->heap, model, DOM_CONTENT_SVG, &document);
		xml_document_destroy(model);
		if (error == ENOMEM)
			return ENOMEM;
		if (error == 0 && document != NULL) {
			*root = &document->node.cell;
			error = vm_heap_add_root(page->heap, root);
			if (error != 0) {
				*root = NULL;
				return error;
			}
			if (svg_find_root(&document->node, 0) != NULL)
				return 0;
			vm_heap_remove_root(page->heap, root);
			*root = NULL;
		}
	}
	if (!has_plain)
		return ENOTSUP;

	/* The text as UTF-16, then into the document. */
	wb_units_init(&units);
	error = wb_utf8_to_units(bytes + start, length - start, &units);
	if (error == 0)
		error = page_svg_parse_units(page, units.data, units.length, root);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the root keeps the parsed document. */
	return 0;
}

/*
 * Parses the text of an SVG document, as the HTML parser reads it with no script, into a new document of the page's
 * heap, which a root of the heap at *root keeps (the slot stays where it is until the caller removes the root; *root
 * is NULL when this fails).
 *
 * Returns 0 or an errno value.
 */
int
page_svg_parse_units(
	struct page *page,
	const uint16_t *units,
	size_t length,
	struct vm_cell **root)
{
	struct dom_document *document;
	struct html_parser *parser;
	int error;

	*root = NULL;

	/* The document the text goes into, kept while it is parsed. */
	document = dom_document_create(page->heap);
	if (document == NULL)
		return ENOMEM;
	*root = &document->node.cell;
	error = vm_heap_add_root(page->heap, root);
	if (error != 0) {
		*root = NULL;
		return error;
	}

	/* The parse, of the whole text at once. */
	error = html_parser_create(&parser, document, 0);
	if (error == 0) {
		error = html_parser_feed(parser, units, length);
		if (error == 0)
			error = html_parser_finish(parser);
		html_parser_destroy(parser);
	}
	if (error != 0) {
		vm_heap_remove_root(page->heap, root);
		*root = NULL;
		return error;
	}

	/* Succeeded: the root keeps the parsed document. */
	return 0;
}

/*
 * Finds the first svg element of a document, or NULL.
 */
struct dom_element *
page_svg_first(
	struct dom_document *document)
{
	struct dom_element *svg;

	/* Looks in tree order. */
	svg = svg_find_root(&document->node, 0);

	/* Succeeded: the element, or none. */
	return svg;
}

/*
 * Draws the bytes of an SVG image (an <img>, a CSS url() or a data: URL that
 * names an SVG document) into a bitmap: the text is parsed into a scratch
 * document of the page's heap and its first <svg> is drawn as an inline one.
 *
 * Returns 0, ENOTSUP for bytes that are not SVG, or an errno value.
 */
int
page_svg_decode(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap,
	int width,
	int height)
{
	int error;

	/* Held within the bounds of a picture that is shown. */
	error = svg_image_decode(page, bytes, length, bitmap, width, height, 0);
	if (error != 0)
		return error;

	/* Succeeded: the picture is drawn. */
	return 0;
}

/*
 * Draws the bytes of an SVG image as page_svg_decode does, into a bitmap of
 * exactly the size asked, however large: the caller bounds it.
 *
 * Returns 0, ENOTSUP for bytes that are not SVG, or an errno value.
 */
int
page_svg_decode_exact(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap,
	int width,
	int height)
{
	int error;

	/* Never drawn smaller than asked. */
	error = svg_image_decode(page, bytes, length, bitmap, width, height, 1);
	if (error != 0)
		return error;

	/* Succeeded: the picture is drawn at the size. */
	return 0;
}

/* Parses the bytes of an SVG image and draws its first svg element (page_svg_decode). */
static int
svg_image_decode(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap,
	int width,
	int height,
	int exact)
{
	struct dom_document *document;
	struct dom_element *svg;
	struct vm_cell *root;
	int dashed;
	int error;

	/* The text, parsed into a scratch document which the heap's roots keep while it is drawn. */
	error = page_svg_parse(page, bytes, length, &root);
	if (error != 0)
		return error;
	document = (struct dom_document *)root;

	/* Whether its strokes are drawn in dashes is told once, from the whole document. */
	dashed = svg_image_dashed(&document->node);

	/* The first svg element of the document. */
	svg = svg_find_root(&document->node, 0);
	if (error == 0 && svg == NULL)
		error = ENOTSUP;

	/*
	 * Its text is drawn with the page's fonts, which an image that arrives
	 * before the first layout (a file, a data: URL, a cached one) would
	 * otherwise be drawn without: opened here as the layout would open them.
	 */
	if (error == 0 && !page->text_open && page->font_paths != NULL)
		(void)page_open_fonts(page, page->font_paths);
	if (error == 0)
		error = svg_image_render(page, svg, bitmap, width, height, dashed, 0, exact);
	vm_heap_remove_root(page->heap, &root);
	return error;
}

/*
 * Tells the size an SVG document's root element gives it, styled by the
 * document's own sheets as an image of it is, with no pixels
 * (page_svg_measure).
 *
 * Returns 0, or an errno value (EINVAL for an svg with no area).
 */
int
page_svg_measure_document(
	struct page *page,
	struct dom_element *svg,
	struct img_bitmap *bitmap)
{
	int error;

	error = svg_image_render(page, svg, bitmap, 0, 0, 0, 1, 0);
	if (error != 0)
		return error;

	/* Succeeded: the bitmap tells the size. */
	return 0;
}

/*
 * Tells whether an SVG image's strokes are drawn in their dashes.
 *
 * Only the dashes the attributes and the style attributes give are known
 * here.  A picture whose sheet or animation could set them otherwise is drawn
 * with solid strokes, as an inline svg is: a line drawn in by moving its dash
 * offset starts out hidden, and would never be seen.
 *
 * Returns 1 for a document with no style element, no xml-stylesheet and no
 * animation element, or 0.
 */
static int
svg_image_dashed(
	const struct dom_node *root)
{
	static const char *const animations[] = { "animate", "animateColor", "animateMotion", "animateTransform", "set" };
	const struct dom_element *element;
	const struct dom_node *node;
	size_t index;
	int same;

	/* Looks at every node below the root, in tree order. */
	node = root;
	while (node != NULL) {
		/* A sheet the image names, which is not read, could set the dashes. */
		if (node->type == DOM_COMMENT) {
			same = svg_comment_names_sheet((const struct dom_character_data *)node);
			if (same)
				return 0;
		}
		if (node->type == DOM_PROCESSING_INSTRUCTION &&
		    ((const struct dom_character_data *)node)->target != NULL &&
		    vm_string_equal_ascii(((const struct dom_character_data *)node)->target, "xml-stylesheet"))
			return 0;

		element = NULL;
		if (node->type == DOM_ELEMENT)
			element = (const struct dom_element *)node;

		/* A sheet of the image's own (svg_image_sheets) can set the dashes. */
		if (element != NULL && (element->ns == DOM_NS_SVG || element->ns == DOM_NS_HTML)) {
			same = vm_string_equal_ascii(element->local_name, "style");
			if (same)
				return 0;
		}

		/* So can an animation of an attribute. */
		if (element != NULL && element->ns == DOM_NS_SVG) {
			for (index = 0; index < sizeof(animations) / sizeof(animations[0]); index++) {
				same = vm_string_equal_ascii(element->local_name, animations[index]);
				if (same)
					return 0;
			}
		}

		/* Goes down to the first child, when there is one. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}

		/* Else goes on after the node, or after the nearest one above it that has a next. */
		while (node != root && node->next == NULL)
			node = node->parent;

		/* Ends when the climb came back to the root. */
		if (node == root)
			break;

		node = node->next;
	}

	/* Succeeded: nothing but the attributes sets the dashes. */
	return 1;
}

/*
 * Tells whether a comment of an SVG image is an xml-stylesheet instruction.
 *
 * The image's text is parsed as HTML, which has no processing instructions:
 * it makes a comment of one, whose text starts with the question mark.
 */
static int
svg_comment_names_sheet(
	const struct dom_character_data *comment)
{
	static const char name[] = "?xml-stylesheet";
	size_t index;

	/* Too short to hold the name. */
	if (comment->data.length < sizeof(name) - 1U)
		return 0;

	/* Compares the start of the text. */
	for (index = 0; index < sizeof(name) - 1U; index++) {
		if (comment->data.data[index] != (unsigned char)name[index])
			return 0;
	}

	/* The comment is the instruction. */
	return 1;
}

/*
 * Draws an SVG image's root element: when its document has style elements,
 * the elements are styled by an engine of the image's own that holds their
 * sheets (as an inline svg's are by the page's), else by their attributes.
 * dashed is whether its strokes are drawn in their dashes (svg_image_dashed).
 */
static int
svg_image_render(
	struct page *page,
	struct dom_element *svg,
	struct img_bitmap *bitmap,
	int width,
	int height,
	int dashed,
	int measure,
	int exact)
{
	struct dom_element *chain[SVG_DEPTH + 1];
	struct page_svg_paint paint;
	struct css_engine *engine;
	struct css_style *styles;
	struct dom_node *up;
	float device_scale;
	int count;
	int index;
	int error;

	device_scale = page != NULL && page->device_scale > 0.0 ? (float)page->device_scale : 1.0f;

	/* Without a sheet (and without any basic-shape clip-path in a style attribute), the attributes alone. */
	engine = NULL;
	error = svg_image_sheets(page, &svg->node.document->node, &engine, 0);
	if (error == 0 && engine == NULL && svg_image_needs_css(&svg->node, 0)) {
		error = css_engine_create(&engine, page->heap);
		if (error == 0)
			css_engine_set_color_scheme(engine, page->dark);
	}
	if (error != 0 || engine == NULL) {
		css_engine_destroy(engine);
		if (error != 0)
			return error;
		if (measure)
			return page_svg_measure(svg, NULL, bitmap);
		return svg_render(svg, bitmap, width, height, 1, dashed, exact, device_scale, NULL, &page->text, NULL);
	}

	/* The root's style, from the document's element down to it. */
	count = 0;
	for (up = &svg->node; up != NULL && up->type == DOM_ELEMENT && count <= SVG_DEPTH; up = up->parent) {
		chain[count] = (struct dom_element *)up;
		count++;
	}
	styles = malloc(2U * sizeof(*styles));
	if (styles == NULL) {
		css_engine_destroy(engine);
		return ENOMEM;
	}
	for (index = count - 1; index >= 0 && error == 0; index--)
		error = css_engine_compute(engine, chain[index], index == count - 1 ? NULL : &styles[(index + 1) & 1], &styles[index & 1]);

	/* Drawn as an inline svg with that style, the image's root opacity fading the whole picture. */
	if (error == 0) {
		memset(&paint, 0, sizeof(paint));
		paint.color = styles[0].color;
		paint.fill = styles[0].fill_color;
		paint.stroke = styles[0].stroke_color;
		paint.fill_kind = styles[0].fill_kind;
		paint.stroke_kind = styles[0].stroke_kind;
		paint.css = engine;
		paint.style = &styles[0];
		paint.font_size = styles[0].font_size;
		paint.font_weight = styles[0].font_weight;
		paint.monospace = styles[0].generic_family == CSS_FAMILY_MONOSPACE;
		paint.text = &page->text;
		if (measure)
			error = page_svg_measure(svg, &paint, bitmap);
		else
			error = svg_render(svg, bitmap, width, height, 1, dashed, exact, device_scale, &paint, &page->text, NULL);
	}
	free(styles);
	css_engine_destroy(engine);
	return error;
}

/* Tells whether a single inline style declaration is handled by the fast path without creating a CSS engine. */
static int
svg_fast_style_handles(
	const struct vm_string *text,
	size_t name_start,
	size_t name_length,
	size_t value_start,
	size_t value_length,
	int root)
{
	static const char *const extra_names[] = { "display", "mask-type", "stop-color", "stop-opacity" };
	uint16_t name_buf[32];
	uint16_t prefix[4];
	uint16_t unit;
	size_t index;
	size_t at;
	int matched;

	/* No name as long as this is one that matters. */
	if (name_length == 0U || name_length > sizeof(name_buf) / sizeof(name_buf[0]))
		return 1;

	/* Copies the property name into a small stack buffer for matching. */
	for (index = 0; index < name_length; index++)
		name_buf[index] = vm_string_at(text, name_start + index);

	/* Values containing var( or calc( require the CSS engine. */
	for (at = 0; at + 4U <= value_length; at++) {
		for (index = 0; index < 4U; index++)
			prefix[index] = vm_string_at(text, value_start + at + index);
		matched = svg_word_is(prefix, 4U, "var(");
		if (matched)
			return 0;
		if (at + 5U <= value_length) {
			unit = vm_string_at(text, value_start + at + 4U);
			if (unit == '(' && svg_word_is(prefix, 4U, "calc"))
				return 0;
		}
	}

	/* Checks the shared svg_fast_style_names table first. */
	for (index = 0; index < sizeof(svg_fast_style_names) / sizeof(svg_fast_style_names[0]); index++) {
		matched = svg_word_is(name_buf, name_length, svg_fast_style_names[index]);
		if (matched)
			return 1;
	}

	/* Checks the other declarations handled directly by svg_style_read, svg_mask_cover and svg_gradient_stop. */
	for (index = 0; index < sizeof(extra_names) / sizeof(extra_names[0]); index++) {
		matched = svg_word_is(name_buf, name_length, extra_names[index]);
		if (matched)
			return 1;
	}

	/* clip-path and mask are handled without CSS only when none or url(...). */
	if (svg_word_is(name_buf, name_length, "clip-path") ||
	    svg_word_is(name_buf, name_length, "mask")) {
		if (value_length == 0U)
			return 1;
		if (value_length >= 4U) {
			for (index = 0; index < 4U; index++)
				prefix[index] = vm_string_at(text, value_start + index);
			if (svg_word_is(prefix, 4U, "none") || svg_word_is(prefix, 4U, "url("))
				return 1;
		}
		return 0;
	}

	/* A slant is the engine's to read; the upright font is what there is without it. */
	if (svg_word_is(name_buf, name_length, "font-style")) {
		for (index = 0; index < value_length && index < sizeof(name_buf) / sizeof(name_buf[0]); index++)
			name_buf[index] = vm_string_at(text, value_start + index);
		return svg_word_is(name_buf, index, "normal");
	}

	/* The names only the engine reads. */
	for (index = 0; index < sizeof(svg_css_style_names) / sizeof(svg_css_style_names[0]); index++) {
		matched = svg_word_is(name_buf, name_length, svg_css_style_names[index]);
		if (matched)
			return 0;
	}
	for (index = 0; !root && index < sizeof(svg_css_geometry_names) / sizeof(svg_css_geometry_names[0]); index++) {
		matched = svg_word_is(name_buf, name_length, svg_css_geometry_names[index]);
		if (matched)
			return 0;
	}

	/* Any other name draws nothing with the engine either. */
	return 1;
}

/* Tells whether an element's style attribute contains any declaration that the fast path cannot handle. */
static int
svg_style_attr_needs_css(
	const struct vm_string *style,
	int root)
{
	size_t pos;
	size_t end;
	size_t colon;
	size_t name_start;
	size_t name_end;
	size_t value_start;
	size_t value_end;
	uint16_t unit;
	int handled;

	/* Declarations longer than svg_style_read's fixed buffer use CSS so nothing is truncated. */
	if (style->length >= 1024U)
		return 1;

	/* Scans semicolon-separated declarations without heap allocation. */
	pos = 0;
	while (pos < style->length) {
		end = pos;
		colon = style->length;
		while (end < style->length) {
			unit = vm_string_at(style, end);
			if (unit == ';')
				break;
			if (unit == ':' && colon == style->length)
				colon = end;
			end++;
		}
		if (colon < end) {
			name_start = pos;
			while (name_start < colon) {
				unit = vm_string_at(style, name_start);
				if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
					break;
				name_start++;
			}
			name_end = colon;
			while (name_end > name_start) {
				unit = vm_string_at(style, name_end - 1U);
				if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
					break;
				name_end--;
			}
			value_start = colon + 1U;
			while (value_start < end) {
				unit = vm_string_at(style, value_start);
				if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
					break;
				value_start++;
			}
			value_end = end;
			while (value_end > value_start) {
				unit = vm_string_at(style, value_end - 1U);
				if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
					break;
				value_end--;
			}
			if (name_end > name_start) {
				handled = svg_fast_style_handles(style,
								 name_start,
								 name_end - name_start,
								 value_start,
								 value_end - value_start,
								 root);
				if (!handled)
					return 1;
			}
		}
		pos = end < style->length ? end + 1U : end;
	}

	/* Every declaration in the style attribute is handled by the fast path. */
	return 0;
}

/* Tells whether an SVG image without style sheets has an attribute or inline style declaration that needs the CSS engine. */
static int
svg_image_needs_css(
	const struct dom_node *node,
	int depth)
{
	static const char *const css_attrs[] = {
		"transform-origin", "transform-box", "translate", "rotate", "scale", "filter"
	};
	const struct dom_element *element;
	const struct dom_node *child;
	const struct vm_string *attr_name;
	const struct vm_string *attr_value;
	uint16_t prefix[4];
	uint16_t unit;
	size_t index;
	size_t attr;
	size_t start;
	size_t end;
	int needs;

	if (depth > SVG_DEPTH)
		return 0;
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		if (element->ns == DOM_NS_SVG) {
			/* Checks each attribute for CSS-only presentation attributes or unhandled style declarations. */
			for (index = 0; index < element->attribute_count; index++) {
				if (element->attributes[index].ns != DOM_NS_NONE)
					continue;
				attr_name = element->attributes[index].name;
				attr_value = element->attributes[index].value;
				for (attr = 0; attr < sizeof(css_attrs) / sizeof(css_attrs[0]); attr++) {
					if (svg_same_name(attr_name, css_attrs[attr]))
						return 1;
				}
				if (svg_same_name(attr_name, "clip-path")) {
					start = 0;
					while (start < attr_value->length) {
						unit = vm_string_at(attr_value, start);
						if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\r' && unit != '\f')
							break;
						start++;
					}
					end = attr_value->length;
					if (end > start) {
						needs = 1;
						if (end - start >= 4U) {
							for (attr = 0; attr < 4U; attr++)
								prefix[attr] = vm_string_at(attr_value, start + attr);
							if (svg_word_is(prefix, 4U, "none") || svg_word_is(prefix, 4U, "url("))
								needs = 0;
						}
						if (needs)
							return 1;
					}
				} else if (svg_same_name(attr_name, "style")) {
					needs = svg_style_attr_needs_css(attr_value, depth == 0);
					if (needs)
						return 1;
				}
			}
		}
	}

	/* Checks descendant elements recursively. */
	for (child = node->first_child; child != NULL; child = child->next) {
		needs = svg_image_needs_css(child, depth + 1);
		if (needs)
			return 1;
	}

	/* Nothing in this subtree requires the CSS engine. */
	return 0;
}

/* Adds the sheets of the style elements of an SVG image's document, in tree order, to an engine made at the first one. */
static int
svg_image_sheets(
	struct page *page,
	struct dom_node *node,
	struct css_engine **engine,
	int depth)
{
	const struct css_media *media;
	struct dom_character_data *text;
	struct dom_element *element;
	struct dom_node *child;
	struct css_sheet *sheet;
	struct wb_units units;
	int present;
	int error;

	if (depth > SVG_DEPTH)
		return 0;

	/* A style element's sheet is its Text and CDATA children's text, under its media attribute's list. */
	element = (struct dom_element *)node;
	if (node->type == DOM_ELEMENT && (element->ns == DOM_NS_SVG || element->ns == DOM_NS_HTML) &&
	    vm_string_equal_ascii(element->local_name, "style")) {
		if (*engine == NULL) {
			error = css_engine_create(engine, page->heap);
			if (error != 0)
				return error;
			css_engine_set_color_scheme(*engine, page->dark);
		}
		media = NULL;
		wb_units_init(&units);
		error = bind_style_sheet_media(element, &units, &present);
		if (error == 0 && present)
			error = css_engine_parse_media(*engine, units.data, units.length, &media);
		units.length = 0;
		for (child = node->first_child; child != NULL && error == 0; child = child->next) {
			if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
				continue;
			text = (struct dom_character_data *)child;
			error = wb_units_append(&units, text->data.data, text->data.length);
		}
		sheet = NULL;
		if (error == 0)
			error = css_sheet_create(&sheet, page->heap, units.data, units.length);
		wb_units_release(&units);
		if (error == 0)
			error = css_engine_add_owned(*engine, sheet, &media, 1U, 0);
		if (error == 0)
			return 0;
		css_sheet_destroy(sheet);

		/* A sheet that does not parse adds no rules. */
		return error == ENOMEM ? error : 0;
	}

	/* The children, in tree order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = svg_image_sheets(page, child, engine, depth + 1);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Finds the first svg element of a tree (depth first). */
static struct dom_element *
svg_find_root(
	struct dom_node *node,
	int depth)
{
	struct dom_element *found;
	struct dom_node *child;

	if (depth > SVG_DEPTH)
		return NULL;
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->ns == DOM_NS_SVG &&
	    ((struct dom_element *)node)->tag == DOM_TAG_SVG)
		return (struct dom_element *)node;
	for (child = node->first_child; child != NULL; child = child->next) {
		found = svg_find_root(child, depth + 1);
		if (found != NULL)
			return found;
	}
	return NULL;
}

/* Adds a polygon of points to a shape, oriented so every polygon of a stroke winds the same way. */
static int
svg_stroke_polygon(
	struct svg_shape *shape,
	const float *xs,
	const float *ys,
	int count)
{
	struct svg_point *grown;
	float area;
	int index;
	int source;
	size_t capacity;

	area = 0.0f;
	for (index = 0; index < count; index++) {
		source = (index + 1) % count;
		area += xs[index] * ys[source] - xs[source] * ys[index];
	}
	if (shape->count + (size_t)count > SVG_POINTS_MAX)
		return 0;
	while (shape->count + (size_t)count > shape->capacity) {
		capacity = shape->capacity == 0U ? 256U : shape->capacity * 2U;
		grown = realloc(shape->points, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		shape->points = grown;
		shape->capacity = capacity;
	}
	for (index = 0; index < count; index++) {
		source = area >= 0.0f ? index : count - 1 - index;
		shape->points[shape->count].x = xs[source];
		shape->points[shape->count].y = ys[source];
		shape->points[shape->count].begin = index == 0;
		shape->points[shape->count].closed = 1;
		shape->count++;
	}
	return 0;
}

/* Adds a disc (a round join or cap) of a radius at a point. */
static int
svg_stroke_disc(
	struct svg_shape *out,
	float x,
	float y,
	float radius)
{
	float xs[16];
	float ys[16];
	int index;

	for (index = 0; index < 16; index++) {
		xs[index] = x + radius * (float)cos((double)index * 3.14159265358979 / 8.0);
		ys[index] = y + radius * (float)sin((double)index * 3.14159265358979 / 8.0);
	}
	return svg_stroke_polygon(out, xs, ys, 16);
}

/*
 * Finds the unit direction of the first segment of nonzero length after a
 * segment of the subpath from first to last (wrapping round a closed one).
 * Returns 0 when there is none, as at an open subpath's end.
 */
static int
svg_stroke_ahead(
	const struct svg_shape *shape,
	size_t first,
	size_t last,
	size_t segments,
	int closed,
	size_t point,
	float *dx,
	float *dy)
{
	const struct svg_point *from;
	const struct svg_point *to;
	size_t ahead;
	float length;

	for (ahead = point + 1U; ahead < point + segments; ahead++) {
		if (!closed && ahead >= segments)
			return 0;
		from = &shape->points[first + ahead % (last - first)];
		to = &shape->points[first + (ahead + 1U) % (last - first)];
		length = (float)sqrt((double)((to->x - from->x) * (to->x - from->x) + (to->y - from->y) * (to->y - from->y)));
		if (length >= 0.0001f) {
			*dx = (to->x - from->x) / length;
			*dy = (to->y - from->y) / length;
			return 1;
		}
	}
	return 0;
}

/*
 * Adds the miter or bevel join at a corner, on the outer side of the turn from
 * the unit direction (dx0, dy0) to (dx1, dy1): the triangle of the vertex and
 * the two outer corners, and for a miter within the limit the triangle out to
 * the miter point.  Collinear segments and a turn back on itself have none.
 */
static int
svg_stroke_join(
	struct svg_shape *out,
	const struct svg_style *style,
	float x,
	float y,
	float dx0,
	float dy0,
	float dx1,
	float dy1,
	float half)
{
	float xs[4];
	float ys[4];
	float cross;
	float factor;
	float side;

	cross = dx0 * dy1 - dy0 * dx1;
	factor = 1.0f + dx0 * dx1 + dy0 * dy1;
	if (fabsf(cross) < 1e-6f || factor <= 0.0f)
		return 0;
	side = cross > 0.0f ? -half : half;
	xs[0] = x;
	ys[0] = y;
	xs[1] = x - dy0 * side;
	ys[1] = y + dx0 * side;
	xs[2] = x - (dy0 + dy1) * side / factor;
	ys[2] = y + (dx0 + dx1) * side / factor;
	xs[3] = x - dy1 * side;
	ys[3] = y + dx1 * side;
	if (style->stroke_join == 0 && factor * style->stroke_miterlimit * style->stroke_miterlimit >= 2.0f)
		return svg_stroke_polygon(out, xs, ys, 4);
	xs[2] = xs[3];
	ys[2] = ys[3];
	return svg_stroke_polygon(out, xs, ys, 3);
}

/*
 * Strokes a shape in dashes.  The outline is worked out in user space, where the dashes are measured, by the vector
 * stroker, and filled as one nonzero shape.  The element's pathLength is the length its dashes are told in.  drawn is 0
 * when the pattern gives no dashes or more pieces than a shape has points: the stroke is then a solid one.
 */
static int
svg_stroke_dashed(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_shape *shape,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	uint32_t color,
	float alpha,
	const struct svg_source *source,
	int *drawn)
{
	struct vec_stroke_style stroke;
	struct vec_matrix device;
	struct vec_lines center;
	struct vec_lines pieces;
	struct svg_matrix inverse;
	struct svg_shape outline;
	const struct svg_point *from;
	const struct vec_contour *contour;
	float scale;
	float length;
	float path_length;
	float total;
	float x;
	float y;
	unsigned flags;
	unsigned at;
	size_t index;
	size_t vertex;
	int invertible;
	int error;

	/* Leaves the stroke to the solid one when the transform has no inverse. */
	*drawn = 0;
	invertible = svg_matrix_invert(matrix, &inverse);
	if (!invertible)
		return 0;

	/* Leaves it also for a pattern of no length, or of one a float does not hold. */
	total = 0.0f;
	for (at = 0; at < style->dash_count; at++)
		total += style->dashes[at];
	if (!(total > 0.0f) || !isfinite(total))
		return 0;

	/* Starts with no lines. */
	vec_lines_init(&center);
	vec_lines_init(&pieces);

	/* Takes the outline's points back into user space. */
	error = 0;
	for (index = 0; index < shape->count && error == 0; index++) {
		from = &shape->points[index];
		x = inverse.a * from->x + inverse.c * from->y + inverse.e;
		y = inverse.b * from->x + inverse.d * from->y + inverse.f;
		flags = from->smooth ? 0U : VEC_VERTEX_CORNER;

		/* Goes on with the subpath. */
		if (index != 0U && !from->begin) {
			error = vec_lines_add(&center, x, y, flags);
			continue;
		}

		/* Begins another, closed as the shape's is. */
		error = vec_lines_begin(&center, x, y, flags);
		if (error == 0 && from->closed)
			vec_lines_close(&center);
	}

	/* Sets the width of the stroke, as thin as a solid one at the least. */
	memset(&stroke, 0, sizeof(stroke));
	scale = sqrtf(fabsf(matrix->a * matrix->d - matrix->b * matrix->c));
	stroke.width = style->stroke_width;
	if (stroke.width * scale < 0.5f)
		stroke.width = 0.5f / scale;

	/* Sets the ends of its dashes. */
	stroke.cap = VEC_CAP_BUTT;
	if (style->stroke_cap == 1)
		stroke.cap = VEC_CAP_ROUND;
	else if (style->stroke_cap == 2)
		stroke.cap = VEC_CAP_SQUARE;

	/* Sets its corners. */
	stroke.join = VEC_JOIN_MITER;
	if (style->stroke_join == 1)
		stroke.join = VEC_JOIN_ROUND;
	else if (style->stroke_join == 2)
		stroke.join = VEC_JOIN_BEVEL;

	/* Sets the pattern. */
	stroke.miter_limit = style->stroke_miterlimit;
	stroke.dashes = style->dashes;
	stroke.dash_count = style->dash_count;
	stroke.dash_offset = style->dash_offset;
	stroke.dash_scale = 1.0f;
	stroke.tolerance = VEC_TOLERANCE_DEFAULT;

	/* Scales the pattern, which is told in the lengths of a path of pathLength in all. */
	path_length = svg_parse_attribute_number(element, "pathLength", style->font_size, 0.0f);
	if (error == 0 && path_length > 0.0f) {
		length = 0.0f;
		for (index = 0; index < center.contour_count; index++)
			length += vec_contour_length(&center, index);

		/* A path of no length keeps the pattern as it is. */
		if (length > 0.0f)
			stroke.dash_scale = length / path_length;
	}

	/* Makes the pieces of the stroke, in device space. */
	device.a = matrix->a;
	device.b = matrix->b;
	device.c = matrix->c;
	device.d = matrix->d;
	device.e = matrix->e;
	device.f = matrix->f;
	if (error == 0)
		error = vec_stroke(&center, &stroke, &device, &pieces);
	vec_lines_release(&center);

	/* Reports that memory ran out. */
	if (error == ENOMEM) {
		vec_lines_release(&pieces);
		return ENOMEM;
	}

	/* Leaves the stroke to the solid one when it has no pieces to give, or more than a shape holds. */
	if (error != 0 || pieces.vertex_count > SVG_POINTS_MAX) {
		vec_lines_release(&pieces);
		return 0;
	}

	/* From here the stroke is drawn; dashes that leave nothing draw nothing. */
	*drawn = 1;
	if (pieces.vertex_count < 3U) {
		vec_lines_release(&pieces);
		return 0;
	}

	/* Makes one shape of the pieces. */
	memset(&outline, 0, sizeof(outline));
	outline.points = calloc(pieces.vertex_count, sizeof(*outline.points));
	if (outline.points == NULL) {
		vec_lines_release(&pieces);
		return ENOMEM;
	}
	for (index = 0; index < pieces.contour_count; index++) {
		contour = &pieces.contours[index];
		for (vertex = 0; vertex < contour->count; vertex++) {
			outline.points[outline.count].x = pieces.vertices[contour->first + vertex].x;
			outline.points[outline.count].y = pieces.vertices[contour->first + vertex].y;
			outline.points[outline.count].begin = vertex == 0U;
			outline.points[outline.count].closed = 1;
			outline.count++;
		}
	}

	vec_lines_release(&pieces);

	/* Fills it. */
	error = svg_fill_source(canvas, &outline, color, alpha, SVG_NONZERO, source);
	free(outline.points);
	if (error != 0)
		return error;

	/* Succeeded: the dashes are drawn. */
	return 0;
}

/*
 * Strokes a shape: each segment becomes a rectangle of the stroke's width, each
 * corner the style's join (a point inside a flattened curve a round one) and
 * each round cap a disc, all filled together as one nonzero shape.  A stroke in
 * dashes is svg_stroke_dashed's.
 */
static int
svg_stroke(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_shape *shape,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	uint32_t color,
	float alpha,
	const struct svg_source *source)
{
	struct svg_shape outline;
	float xs[4];
	float ys[4];
	float half;
	float scale;
	float dx;
	float dy;
	float length;
	float nx;
	float ny;
	float ex0;
	float ey0;
	float ex1;
	float ey1;
	float tx;
	float ty;
	size_t first;
	size_t last;
	size_t point;
	size_t next;
	size_t segments;
	int closed;
	int error;
	int drawn;

	/* Draws the stroke in dashes; a pattern that gives none leaves a solid one. */
	if (style->dash_count != 0U && canvas->run->dashed) {
		error = svg_stroke_dashed(canvas, element, shape, matrix, style, color, alpha, source, &drawn);
		if (error != 0 || drawn)
			return error;
	}

	/* The width in device pixels, by the transform's scale. */
	scale = (float)sqrt((double)fabsf(matrix->a * matrix->d - matrix->b * matrix->c));
	half = style->stroke_width * scale / 2.0f;
	if (half <= 0.0f)
		return 0;
	if (half < 0.25f)
		half = 0.25f;
	memset(&outline, 0, sizeof(outline));
	error = 0;
	first = 0;
	while (first < shape->count && error == 0) {
		/* One subpath. */
		last = first + 1U;
		while (last < shape->count && !shape->points[last].begin)
			last++;
		closed = shape->points[first].closed;
		segments = last - first;
		if (!closed)
			segments--;
		for (point = 0; point < segments && error == 0; point++) {
			next = first + (point + 1U) % (last - first);
			ex0 = shape->points[first + point].x;
			ey0 = shape->points[first + point].y;
			ex1 = shape->points[next].x;
			ey1 = shape->points[next].y;
			dx = ex1 - ex0;
			dy = ey1 - ey0;
			length = (float)sqrt((double)(dx * dx + dy * dy));
			if (length < 0.0001f)
				continue;
			dx /= length;
			dy /= length;
			nx = -dy * half;
			ny = dx * half;

			/* Square caps extend an open path's ends. */
			if (!closed && style->stroke_cap == 2) {
				if (point == 0) {
					ex0 -= dx * half;
					ey0 -= dy * half;
				}
				if (point + 1U == segments) {
					ex1 += dx * half;
					ey1 += dy * half;
				}
			}
			xs[0] = ex0 + nx;
			ys[0] = ey0 + ny;
			xs[1] = ex1 + nx;
			ys[1] = ey1 + ny;
			xs[2] = ex1 - nx;
			ys[2] = ey1 - ny;
			xs[3] = ex0 - nx;
			ys[3] = ey0 - ny;
			error = svg_stroke_polygon(&outline, xs, ys, 4);

			/* A joint at the segment's end: the style's join at a corner, else round (and so at an open path's end with round caps). */
			if (error == 0 && (closed || point + 1U < segments) && !shape->points[next].smooth && style->stroke_join != 1) {
				if (svg_stroke_ahead(shape, first, last, segments, closed, point, &tx, &ty))
					error = svg_stroke_join(&outline, style, shape->points[next].x, shape->points[next].y, dx, dy, tx, ty, half);
			} else if (error == 0 && half > 0.6f && (closed || point + 1U < segments || style->stroke_cap == 1))
				error = svg_stroke_disc(&outline, shape->points[next].x, shape->points[next].y, half);
			if (error == 0 && half > 0.6f && point == 0 && !closed && style->stroke_cap == 1)
				error = svg_stroke_disc(&outline, shape->points[first].x, shape->points[first].y, half);
		}
		first = last;
	}
	if (error == 0 && outline.count >= 3U)
		error = svg_fill_source(canvas, &outline, color, alpha, SVG_NONZERO, source);
	free(outline.points);
	return error;
}

/* Draws one node: a group passes its matrix and style on to its children; a shape is drawn. */
static int
svg_draw_node(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	int depth)
{
	if (svg_name_is(element, "svg"))
		return svg_draw_viewport(canvas, element, NULL, matrix, style, depth);
	if (svg_name_is(element, "g") || svg_name_is(element, "a") || svg_name_is(element, "switch"))
		return svg_walk(canvas, &element->node, matrix, style, depth + 1);

	/*
	 * What a cover's foreignObject is painted over is in neither of its drawings (a hit test looks at all).  The content
	 * of a clip path or a mask is drawn wherever it stands.
	 */
	if (canvas->run->cover != NULL &&
	    !canvas->run->hit_mode &&
	    !canvas->run->reached &&
	    canvas->run->clip_count == 0 &&
	    !svg_name_is(element, "foreignObject"))
		return 0;
	if (svg_name_is(element, "use"))
		return svg_draw_use(canvas, element, matrix, style, depth);
	if (svg_name_is(element, "foreignObject")) {
		/* Its HTML has boxes of its own; only the one a cover is of is painted, white. */
		if (element != canvas->run->cover || canvas->run->use_count != 0)
			return 0;
		return svg_draw_cover(canvas, style);
	}
	if (svg_name_is(element, "text"))
		return svg_draw_text(canvas, element, matrix, style);
	if (svg_name_is(element, "image"))
		return svg_draw_image(canvas, element, matrix, style);
	return svg_draw_element(canvas, element, matrix, style);
}

/*
 * Takes an element's filter from its computed style into filter; NULL for
 * none, and where one is not drawn: the root's is the box's (the page's
 * painting applies it), a hit test takes the shapes where they stand, a clip
 * path takes their geometry, and a cover is of a foreignObject's box.
 */
static const struct svg_filter_use *
svg_filter_of(
	const struct svg_run *run,
	const struct dom_element *element,
	const struct css_style *computed,
	struct svg_filter_use *filter)
{
	/* No list, no filter. */
	if (computed == NULL || computed->filters == NULL || computed->filter_count <= 0)
		return NULL;

	/* Where a filter is not drawn. */
	if (element == run->root || run->hit_mode || run->cover != NULL || run->clip_count > run->mask_count)
		return NULL;

	/* The list and the zoom its lengths are under. */
	filter->element = element;
	filter->filters = computed->filters;
	filter->count = computed->filter_count;
	if (filter->count > CSS_FILTERS)
		filter->count = CSS_FILTERS;

	/* The zoom its lengths are under. */
	filter->zoom = computed->zoom_eff > 0.0f ? computed->zoom_eff : 1.0f;

	/* Succeeded: the filter. */
	return filter;
}

/*
 * Draws an element (a viewport's children under a clip path or a mask) with
 * its filter: onto a layer of its own, which the filter changes, and that
 * onto the canvas with the opacity.  With no filter, or no layer to be had,
 * it is drawn plain with the opacity on its paints.
 */
static int
svg_draw_filtered(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct dom_element *use,
	int is_viewport,
	float inner_width,
	float inner_height,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	const struct svg_filter_use *filter,
	float opacity,
	int depth)
{
	struct svg_canvas layer;
	struct svg_style plain;
	struct svg_matrix filtered;
	struct svg_matrix local_inner;
	float rect[4];
	float next_width;
	float next_height;
	unsigned long cost;
	int viewport;
	int allowed;
	int layered;
	int error;

	/* A recording keeps shapes alone, not what a filter makes of their pixels. */
	if (filter != NULL && canvas->record != NULL) {
		canvas->record->ineligible = 1;
		filter = NULL;
	}

	/* The layer the filter is applied to, within the share of the picture's layers filters may take. */
	layered = 0;
	cost = (unsigned long)canvas->width * (unsigned long)canvas->height;
	if (filter != NULL && cost <= SVG_FILTER_PIXELS_MAX && canvas->run->layer_pixels <= SVG_FILTER_PIXELS_MAX - cost) {
		allowed = svg_layers_allowed(canvas, 1);
		if (allowed) {
			error = canvas->sink->apart(&layer, canvas);
			if (error == 0)
				layered = 1;
		}
	}

	/* With none, the element as it is, faded by its paints. */
	if (!layered) {
		plain = *style;
		plain.opacity *= opacity;
		if (is_viewport)
			return svg_draw_effect_target(canvas, element, 1, inner_width, inner_height, matrix, &plain, depth);

		/* Or as a plain element. */
		return svg_draw_target(canvas, element, use, matrix, &plain, depth);
	}

	/* Drawn, filtered and put on the canvas. */
	if (is_viewport)
		error = svg_draw_effect_target(&layer, element, 1, inner_width, inner_height, matrix, style, depth);
	else
		error = svg_draw_target(&layer, element, use, matrix, style, depth);

	/* A nested viewport's filter is in its inner coordinates, which the drawing applies itself. */
	filtered = *matrix;
	viewport = 0;
	if (!is_viewport && svg_name_is(element, "svg"))
		viewport = element != canvas->run->root;

	/* A <symbol> a <use> draws is one too. */
	if (!is_viewport && svg_name_is(element, "symbol"))
		viewport = use != NULL;

	/* The viewport's own transform. */
	if (viewport) {
		viewport = svg_viewport_transform(element, use, style->font_size, rect, &local_inner, &next_width, &next_height);
		if (viewport)
			svg_matrix_multiply(&filtered, matrix, &local_inner);
	}

	/* The filter on what was drawn. */
	if (error == 0)
		error = svg_filter_layer(&layer, style, filter, &filtered);

	/* The filtered layer onto the canvas with the opacity. */
	if (error == 0)
		error = canvas->sink->join(canvas, &layer, NULL, opacity, 0);

	/* The layer goes. */
	canvas->sink->drop(&layer);

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the element is on the canvas. */
	return 0;
}

/*
 * Applies a filter to what was drawn on a layer: each function or url() of the
 * list in order, on a picture of the pixels it works on.  A CSS function's is
 * the pixels of the picture widened by what it spreads them (no other region
 * cuts them), a url()'s is its filter region.  What the last leaves takes the
 * place of what was drawn.  The picture is copied off the layer only when the
 * first of the list to work on it needs one, so a list that changes nothing
 * leaves the layer as it is.
 */
static int
svg_filter_layer(
	struct svg_canvas *layer,
	const struct svg_style *style,
	const struct svg_filter_use *filter,
	const struct svg_matrix *matrix)
{
	const struct css_filter *function;
	struct svg_filter_image image;
	int box[4];
	int filled;
	int index;
	int row;
	int error;

	/* The box of the pixels drawn, its picture not made yet; none for an element that drew nothing. */
	memset(&image, 0, sizeof(image));
	memset(box, 0, sizeof(box));
	error = 0;
	if (layer->top < layer->bottom && layer->left < layer->right) {
		box[0] = layer->left;
		box[1] = layer->top;
		box[2] = layer->right;
		box[3] = layer->bottom;
	}

	/* Each of the list on what the ones before left; a CSS function makes nothing of nothing. */
	for (index = 0; index < filter->count && error == 0; index++) {
		function = &filter->filters[index];
		filled = box[0] < box[2] && box[1] < box[3];
		if (function->kind == CSS_FILTER_URL)
			error = svg_filter_reference(layer, style, filter, matrix, function, &image, box);
		else if (filled)
			error = svg_filter_css_function(layer, filter, matrix, function, &image, box);
	}

	/* Reports what failed. */
	if (error != 0) {
		svg_filter_image_free(&image);
		return error;
	}

	/* A list that made no picture of the pixels drawn leaves them where they are. */
	filled = box[0] < box[2] && box[1] < box[3];
	if (image.pixels == NULL && filled)
		return 0;

	/* A filter may paint where nothing was drawn. */
	if (image.pixels != NULL) {
		error = svg_cpu_ready(layer);
		if (error != 0) {
			svg_filter_image_free(&image);
			return error;
		}
	}

	/* What was drawn goes, and the filtered picture takes its place. */
	for (row = layer->top; row < layer->bottom && layer->left < layer->right; row++)
		memset(&layer->pixels[((size_t)row * (size_t)layer->width + (size_t)layer->left) * 4U], 0,
		    (size_t)(layer->right - layer->left) * 4U * sizeof(float));
	for (row = box[1]; row < box[3] && image.pixels != NULL; row++)
		memcpy(&layer->pixels[((size_t)row * (size_t)layer->width + (size_t)box[0]) * 4U],
		    &image.pixels[(size_t)(row - box[1]) * (size_t)image.width * 4U], (size_t)image.width * 4U * sizeof(float));
	layer->left = box[0];
	layer->top = box[1];
	layer->right = box[2];
	layer->bottom = box[3];
	svg_filter_image_free(&image);

	/* Succeeded: the layer holds the filtered picture. */
	return 0;
}

/*
 * Makes a picture cover new_box (left, top, right, bottom) of the canvas: the
 * pixels of from (rows of stride pixels, covering from_box) where they meet
 * it, transparent elsewhere.  The picture and its box are replaced (from may be
 * the picture's own pixels); an empty new_box leaves no picture.
 */
static int
svg_filter_resize(
	const float *from,
	int stride,
	const int from_box[4],
	struct svg_filter_image *image,
	int box[4],
	const int new_box[4])
{
	struct svg_filter_image made;
	int left;
	int top;
	int right;
	int bottom;
	int row;
	int error;

	/* Nothing to cover. */
	memset(&made, 0, sizeof(made));
	if (new_box[0] >= new_box[2] || new_box[1] >= new_box[3]) {
		svg_filter_image_free(image);
		memset(box, 0, 4U * sizeof(*box));
		return 0;
	}

	/* A transparent picture of the new box. */
	error = svg_filter_image_make(&made, new_box[2] - new_box[0], new_box[3] - new_box[1]);
	if (error != 0)
		return error;

	/* The pixels where the two meet. */
	left = new_box[0] > from_box[0] ? new_box[0] : from_box[0];
	top = new_box[1] > from_box[1] ? new_box[1] : from_box[1];
	right = new_box[2] < from_box[2] ? new_box[2] : from_box[2];
	bottom = new_box[3] < from_box[3] ? new_box[3] : from_box[3];
	for (row = top; row < bottom && left < right; row++)
		memcpy(&made.pixels[((size_t)(row - new_box[1]) * (size_t)made.width + (size_t)(left - new_box[0])) * 4U],
		    &from[((size_t)(row - from_box[1]) * (size_t)stride + (size_t)(left - from_box[0])) * 4U],
		    (size_t)(right - left) * 4U * sizeof(float));

	/* The picture becomes the new one. */
	svg_filter_image_free(image);
	*image = made;
	memcpy(box, new_box, 4U * sizeof(*box));

	/* Succeeded: the picture covers the box. */
	return 0;
}

/*
 * Makes the picture of a layer cover new_box (svg_filter_resize): one not made
 * yet (no pixels, a box that is not empty) takes its pixels from the layer,
 * which holds the box's.
 */
static int
svg_filter_move(
	const struct svg_canvas *layer,
	struct svg_filter_image *image,
	int box[4],
	const int new_box[4])
{
	const float *from;
	int stride;
	int filled;
	int error;

	/* The picture's own pixels, or the layer's from the box's corner. */
	from = image->pixels;
	stride = image->width;
	filled = box[0] < box[2] && box[1] < box[3];
	if (from == NULL && filled) {
		from = &layer->pixels[((size_t)box[1] * (size_t)layer->width + (size_t)box[0]) * 4U];
		stride = layer->width;
	}
	error = svg_filter_resize(from, stride, box, image, box, new_box);
	if (error != 0)
		return error;

	/* Succeeded: the picture covers the box. */
	return 0;
}

/* Applies one CSS filter function to the picture, widened first by what the function spreads it. */
static int
svg_filter_css_function(
	const struct svg_canvas *layer,
	const struct svg_filter_use *filter,
	const struct svg_matrix *matrix,
	const struct css_filter *function,
	struct svg_filter_image *image,
	int box[4])
{
	struct css_filter scaled;
	float color[4];
	float along_x;
	float along_y;
	float widest;
	float shift_x;
	float shift_y;
	int wider[4];
	int grow_left;
	int grow_top;
	int grow_right;
	int grow_bottom;
	int different;
	int error;

	/* Pixels for a CSS pixel along each axis, and how far the function reaches (a blur by its wider axis). */
	along_x = hypotf(matrix->a, matrix->b) / filter->zoom;
	along_y = hypotf(matrix->c, matrix->d) / filter->zoom;
	widest = along_x > along_y ? along_x : along_y;
	scaled = *function;
	shift_x = 0.0f;
	shift_y = 0.0f;
	if (scaled.kind == CSS_FILTER_BLUR) {
		scaled.amount = function->amount * widest;
	} else if (scaled.kind == CSS_FILTER_DROP_SHADOW) {
		scaled.blur = function->blur * widest;
		svg_filter_shift(matrix, filter->zoom, function->dx, function->dy, &shift_x, &shift_y);
		scaled.dx = shift_x;
		scaled.dy = shift_y;
	}

	/* How far the scaled function reaches. */
	layer_filter_outset(&scaled, 1, 1, &grow_left, &grow_top, &grow_right, &grow_bottom);

	/* The picture widened, within the canvas. */
	wider[0] = box[0] - grow_left > 0 ? box[0] - grow_left : 0;
	wider[1] = box[1] - grow_top > 0 ? box[1] - grow_top : 0;
	wider[2] = box[2] + grow_right < layer->width ? box[2] + grow_right : layer->width;
	wider[3] = box[3] + grow_bottom < layer->height ? box[3] + grow_bottom : layer->height;
	different = memcmp(wider, box, sizeof(wider));
	if (different != 0 || image->pixels == NULL) {
		error = svg_filter_move(layer, image, box, wider);
		if (error != 0)
			return error;
	}

	/* The function: a blur, a drop shadow or a color function. */
	if (function->kind == CSS_FILTER_BLUR) {
		error = svg_filter_blur(image, function->amount * along_x, function->amount * along_y);
	} else if (function->kind == CSS_FILTER_DROP_SHADOW) {
		color[0] = (float)((function->color >> 16) & 0xffU) / 255.0f;
		color[1] = (float)((function->color >> 8) & 0xffU) / 255.0f;
		color[2] = (float)(function->color & 0xffU) / 255.0f;
		color[3] = (float)(function->color >> 24) / 255.0f;
		error = svg_filter_shadow(image, color, function->blur * along_x, function->blur * along_y, shift_x, shift_y);
	} else {
		svg_filter_function(image, function);
	}

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the function is applied. */
	return 0;
}

/*
 * Applies the <filter> a url() of the list names to the picture, which becomes
 * its filter region's.  A url() that names no <filter> is passed over, as is
 * one whose element's box, needed for its units, cannot be told; one whose
 * region is empty, or whose box is, leaves nothing.
 */
static int
svg_filter_reference(
	const struct svg_canvas *layer,
	const struct svg_style *style,
	const struct svg_filter_use *filter,
	const struct svg_matrix *matrix,
	const struct css_filter *function,
	struct svg_filter_image *image,
	int box[4])
{
	struct svg_filter_request request;
	struct svg_filter_flood_context flood;
	struct svg_style plain;
	struct wb_buffer buffer;
	const struct dom_element *target;
	const char *text;
	struct svg_run *run;
	float bbox[4];
	float region[4];
	int pixels[4];
	int boxed;
	int primitive_boxed;
	int found;
	int styled;
	int error;
	int hidden;

	/* The <filter> the url names. */
	run = layer->run;
	target = NULL;
	wb_buffer_init(&buffer);
	if (function->url != NULL) {
		error = wb_buffer_append(&buffer, "url(", 4);
		if (error == 0)
			error = vm_string_to_utf8(function->url, &buffer);

		/* Looked up as a clip path's url is. */
		if (error == 0) {
			text = wb_buffer_string(&buffer);
			target = svg_effect_named(run, filter->element, text, 0, "filter");
		}
	}

	/* The text goes. */
	wb_buffer_release(&buffer);
	if (target == NULL)
		return 0;

	/* A filter that is display: none leaves the element not drawn. */
	memset(pixels, 0, sizeof(pixels));
	hidden = svg_definition_hidden(run, target);
	if (hidden)
		return svg_filter_move(layer, image, box, pixels);

	/* The element's box, for units that are shares of it; an empty one leaves nothing. */
	memset(bbox, 0, sizeof(bbox));
	boxed = svg_mask_boxed(target, "filterUnits", 1);
	primitive_boxed = svg_mask_boxed(target, "primitiveUnits", 0);
	memset(pixels, 0, sizeof(pixels));
	if (boxed || primitive_boxed) {
		error = svg_reference_box(run, filter->element, style, 0, bbox, &found);
		if (error != 0)
			return error;

		/* A box that cannot be told leaves the element unfiltered. */
		if (run->box_unknown)
			return 0;

		/* An element with no box, or an empty one, is not drawn. */
		if (!found || !(bbox[2] > 0.0f) || !(bbox[3] > 0.0f))
			return svg_filter_move(layer, image, box, pixels);
	}

	/* The filter region's pixels, and the picture moved onto them. */
	page_svg_filter_region(target, bbox, style->font_size, svg_view_width, svg_view_height, region);
	svg_filter_region_pixels(layer, matrix, region, pixels);
	error = svg_filter_move(layer, image, box, pixels);
	if (error != 0 || image->pixels == NULL)
		return error;

	/* The primitives' flood colors are styled under the <filter>'s own style. */
	styled = run->use_styled;
	run->use_styled = run->use_count;
	memset(&plain, 0, sizeof(plain));
	svg_content_start(run, target, &plain);
	flood.run = run;
	flood.parent = plain.css;

	/* The primitives, in the picture's pixels. */
	memset(&request, 0, sizeof(request));
	request.filter = target;
	request.matrix[0] = matrix->a;
	request.matrix[1] = matrix->b;
	request.matrix[2] = matrix->c;
	request.matrix[3] = matrix->d;
	request.matrix[4] = matrix->e - (float)box[0];
	request.matrix[5] = matrix->f - (float)box[1];
	memcpy(request.region, region, sizeof(region));
	memcpy(request.box, bbox, sizeof(bbox));
	request.view_width = svg_view_width;
	request.view_height = svg_view_height;
	request.flood = svg_filter_flood_of;
	request.context = &flood;
	request.pixels = &run->layer_pixels;
	request.pixels_max = SVG_FILTER_PIXELS_MAX;
	error = page_svg_filter_apply(&request, image);
	run->use_styled = styled;

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the picture is the filter's result. */
	return 0;
}

/*
 * A <filter>'s region in user units (x, y, width, height): shares of the
 * element's bounding box, or with filterUnits="userSpaceOnUse" lengths, whose
 * percentages are of a viewport of view_width by view_height.
 */
void
page_svg_filter_region(
	const struct dom_element *filter,
	const float box[4],
	float font_size,
	float view_width,
	float view_height,
	float region[4])
{
	float saved_width;
	float saved_height;

	/* Percentages in user units are of the viewport given. */
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	svg_view_width = view_width;
	svg_view_height = view_height;

	/* The region, read as a mask's is (the same attributes and defaults). */
	svg_mask_region_in(filter, "filterUnits", box, font_size, region);
	svg_view_width = saved_width;
	svg_view_height = saved_height;
}

/* The pixels of the canvas a filter region's corners span (left, top, right, bottom); none for an empty region. */
static void
svg_filter_region_pixels(
	const struct svg_canvas *layer,
	const struct svg_matrix *matrix,
	const float region[4],
	int box[4])
{
	float x;
	float y;
	float mapped_x;
	float mapped_y;
	float low_x;
	float low_y;
	float high_x;
	float high_y;
	int corner;

	memset(box, 0, 4U * sizeof(*box));
	if (!(region[2] > 0.0f) || !(region[3] > 0.0f))
		return;

	/* The corners in pixels. */
	low_x = INFINITY;
	low_y = INFINITY;
	high_x = -INFINITY;
	high_y = -INFINITY;
	for (corner = 0; corner < 4; corner++) {
		x = region[0] + ((corner & 1) != 0 ? region[2] : 0.0f);
		y = region[1] + ((corner & 2) != 0 ? region[3] : 0.0f);
		mapped_x = matrix->a * x + matrix->c * y + matrix->e;
		mapped_y = matrix->b * x + matrix->d * y + matrix->f;
		low_x = fminf(low_x, mapped_x);
		low_y = fminf(low_y, mapped_y);
		high_x = fmaxf(high_x, mapped_x);
		high_y = fmaxf(high_y, mapped_y);
	}

	/* Within the canvas (a region that is no number covers none of it). */
	if (!(high_x > 0.0f) || !(high_y > 0.0f) || !(low_x < (float)layer->width) || !(low_y < (float)layer->height))
		return;

	/* The pixels they span, cut to the canvas. */
	box[0] = low_x > 0.0f ? (int)floorf(low_x + 0.001f) : 0;
	box[1] = low_y > 0.0f ? (int)floorf(low_y + 0.001f) : 0;
	box[2] = high_x < (float)layer->width ? (int)ceilf(high_x - 0.001f) : layer->width;
	box[3] = high_y < (float)layer->height ? (int)ceilf(high_y - 0.001f) : layer->height;
}

/* Gives a primitive's flood color and opacity from its computed style; black and 1 with none. */
static void
svg_filter_flood_of(
	void *context,
	const struct dom_element *primitive,
	uint32_t *color,
	float *opacity)
{
	const struct svg_filter_flood_context *flood;
	const struct css_style *computed;
	const struct css_style *kept;
	struct css_style *copy;

	flood = context;
	copy = NULL;
	computed = svg_css_of(flood->run, primitive, flood->parent, &copy, &kept);
	if (computed != NULL) {
		*color = computed->flood_color;
		*opacity = computed->flood_opacity;
	}

	/* A copy for a <use> goes. */
	free(copy);
}

/* Maps an offset of a filter function's (CSS pixels under a zoom) to the bitmap's pixels. */
static void
svg_filter_shift(
	const struct svg_matrix *matrix,
	float zoom,
	float dx,
	float dy,
	float *shift_x,
	float *shift_y)
{
	/* The linear part of the matrix, the offset's translation left out. */
	*shift_x = (matrix->a * dx + matrix->c * dy) / zoom;
	*shift_y = (matrix->b * dx + matrix->d * dy) / zoom;
}

/* Fills the whole canvas white with a style's opacity: the foreignObject of a cover, which what is around it then cuts. */
static int
svg_draw_cover(
	struct svg_canvas *canvas,
	const struct svg_style *style)
{
	struct svg_shape shape;
	struct svg_matrix identity;
	int error;

	/* A hit test found that the clips around the box hold the point: the box is on top of what was drawn before it. */
	if (canvas->run->hit_mode) {
		canvas->run->hit = canvas->run->cover;
		return 0;
	}

	/* What is drawn from here on is painted over the box; the drawing of those shapes alone leaves the box out. */
	canvas->run->reached = 1;
	if (canvas->run->front)
		return 0;

	/* A rectangle of the canvas's pixels. */
	memset(&identity, 0, sizeof(identity));
	identity.a = 1.0f;
	identity.d = 1.0f;
	memset(&shape, 0, sizeof(shape));
	error = svg_shape_rect(&shape, &identity, 0.0f, 0.0f, (float)canvas->width, (float)canvas->height, 0.0f, 0.0f);

	/* Filled white, which the dark drawing of the others leaves white. */
	if (error == 0) {
		canvas->run->covering = 1;
		error = svg_fill(canvas, &shape, 0xffffffffU, style->opacity, SVG_NONZERO);
		canvas->run->covering = 0;
	}
	free(shape.points);
	return error;
}

/*
 * The share of the box at a pixel of a cover: its white on the drawing of the box, over what the shapes painted after it
 * leave open.  Where they leave nothing, the largest share of the eight pixels around is taken: the shapes hide the box
 * there, and a box that reaches under their edges lets no background through when the pictures are stretched.
 */
static float
svg_cover_share(
	const struct svg_canvas *whole,
	const struct svg_canvas *shapes,
	size_t index)
{
	size_t around;
	float open;
	float share;
	float largest;
	int column;
	int row;
	int x;
	int y;

	/* The shapes leave the pixel open: the box's white over the part left. */
	open = 1.0f - shapes->pixels[index * 4U + 3U];
	if (open > SVG_COVER_OPEN) {
		share = whole->pixels[index * 4U] / open;
		if (share > 1.0f)
			share = 1.0f;
		return share;
	}

	/* Hidden by the shapes: the largest share around it (none when all around is hidden or outside the box). */
	x = (int)(index % (size_t)whole->width);
	y = (int)(index / (size_t)whole->width);
	largest = 0.0f;
	for (row = y - 1; row <= y + 1; row++) {
		for (column = x - 1; column <= x + 1; column++) {
			/* A neighbor past the bitmap's edge is none. */
			if (row < 0 || column < 0 || row >= whole->height || column >= whole->width)
				continue;

			/* One the shapes hide too says nothing of the box. */
			around = (size_t)row * (size_t)whole->width + (size_t)column;
			open = 1.0f - shapes->pixels[around * 4U + 3U];
			if (open <= SVG_COVER_OPEN)
				continue;

			share = whole->pixels[around * 4U] / open;
			if (share > largest)
				largest = share;
		}
	}
	if (largest > 1.0f)
		largest = 1.0f;
	return largest;
}

/* The straight 0xAARRGGBB of a premultiplied pixel of the shapes painted over a cover's box. */
static uint32_t
svg_cover_texel(
	const float *pixel)
{
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	uint32_t alpha_byte;
	float alpha;

	/* Nothing covers the pixel. */
	alpha = pixel[3];
	if (alpha <= 0.0f)
		return 0U;
	if (alpha > 1.0f)
		alpha = 1.0f;

	/* The colors without their alpha, each within a byte. */
	red = (uint32_t)(pixel[0] / alpha * 255.0f + 0.5f);
	green = (uint32_t)(pixel[1] / alpha * 255.0f + 0.5f);
	blue = (uint32_t)(pixel[2] / alpha * 255.0f + 0.5f);
	if (red > 255U)
		red = 255U;
	if (green > 255U)
		green = 255U;
	if (blue > 255U)
		blue = 255U;
	alpha_byte = (uint32_t)(alpha * 255.0f + 0.5f);
	return (alpha_byte << 24) | (red << 16) | (green << 8) | blue;
}

/*
 * Finds the element of a kind (a clipPath or a mask) that an element's property of a name (clip-path or mask) names with
 * url(#id): when a computed style is present, it already includes presentation attributes, sheets and style attributes
 * so a missing url means none; with no computed style (NULL), the style attribute's is read before the attribute's.
 * NULL for none, and for one that is being drawn, which is not applied inside itself.
 */
static const struct dom_element *
svg_effect_of(
	const struct svg_run *run,
	const struct dom_element *element,
	const struct css_style *computed,
	const char *name,
	const char *kind)
{
	const struct vm_string *url;
	struct wb_buffer buffer;
	const struct dom_element *found;
	const char *text;
	int other;
	int error;
	int hidden;

	/* The url the computed style holds; when CSS ran, NULL already means none. */
	url = NULL;
	if (computed != NULL) {
		other = strcmp(name, "mask");
		if (other == 0)
			url = computed->mask_image;
		else
			url = computed->clip_url;
		if (url == NULL)
			return NULL;
	}

	/* The value as text: the computed url, or else (without CSS) the style attribute's declaration or the attribute. */
	found = NULL;
	text = NULL;
	wb_buffer_init(&buffer);
	if (url != NULL) {
		error = wb_buffer_append(&buffer, "url(", 4);
		if (error == 0)
			error = vm_string_to_utf8(url, &buffer);
		if (error == 0)
			text = wb_buffer_string(&buffer);
	} else {
		text = svg_style_declaration(element, name, &buffer);
		if (text == NULL)
			text = svg_attribute(element, name, &buffer);
	}
	if (text == NULL) {
		wb_buffer_release(&buffer);
		return NULL;
	}

	/* The element the url() names. */
	found = svg_effect_named(run, element, text, url == NULL, kind);
	wb_buffer_release(&buffer);

	/* A clip path or a mask that is display: none is not applied. */
	hidden = 0;
	if (found != NULL)
		hidden = svg_definition_hidden(run, found);
	if (hidden)
		return NULL;

	/* Succeeded: the element, or NULL. */
	return found;
}

/*
 * Finds the element of a kind that a url(#id) text names, in the element's own
 * document under its outermost svg; NULL for none, and for one that is being
 * drawn, which is not applied inside itself.
 */
static const struct dom_element *
svg_effect_named(
	const struct svg_run *run,
	const struct dom_element *element,
	const char *text,
	int css,
	const char *kind)
{
	char reference[128];
	const struct dom_node *top;
	const struct dom_element *found;
	const char *start;
	size_t length;
	int index;
	int named;

	/* The url(). */
	while (*text == ' ')
		text++;

	/* Only a url() names one. */
	if (strncmp(text, "url(", 4) != 0)
		return NULL;

	/* An id, of an element of the element's own document. */
	text += 4;
	while (*text == ' ')
		text++;
	if (*text == '\'' || *text == '"')
		text++;
	start = strchr(text, '#');
	if (start == NULL || memchr(text, ')', (size_t)(start - text)) != NULL ||
	    !page_reference_local(element->node.document, text, (size_t)(start - text)))
		return NULL;
	start++;
	length = strlen(start);
	if (css)
		length = svg_ref_end(start);
	named = svg_ref_decode(reference, sizeof(reference), start, length, css);
	if (!named)
		return NULL;

	/* The element of that id under the outermost svg. */
	top = &element->node;
	while (top->parent != NULL && top->parent->type == DOM_ELEMENT)
		top = top->parent;
	found = svg_find_id(top, reference, 0);
	if (found != NULL && !svg_name_is(found, kind))
		return NULL;

	/* One being drawn is not applied inside itself. */
	for (index = 0; index < run->clip_count; index++) {
		if (run->clips[index] == found)
			return NULL;
	}

	/* Succeeded: the element, or NULL for an id that names none. */
	return found;
}

/* Reads the value of a declaration of a name in an element's style attribute into the buffer (the last one wins, without its !important); NULL for none. */
static const char *
svg_style_declaration(
	const struct dom_element *element,
	const char *name,
	struct wb_buffer *buffer)
{
	struct wb_buffer declarations;
	const char *cursor;
	const char *property;
	const char *value;
	size_t length;
	size_t wanted;
	int other;
	int found;
	int error;

	/* The attribute's text. */
	wb_buffer_init(&declarations);
	cursor = svg_style_text(element, &declarations);
	if (cursor == NULL) {
		wb_buffer_release(&declarations);
		return NULL;
	}

	/* Each name: value; in turn. */
	found = 0;
	wanted = strlen(name);
	while (*cursor != '\0') {
		/* The spaces and semicolons before a name. */
		while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\f' || *cursor == '\r' || *cursor == ';')
			cursor++;

		/* The name, up to its colon, without the spaces after it. */
		property = cursor;
		while (*cursor != '\0' && *cursor != ':' && *cursor != ';')
			cursor++;
		length = (size_t)(cursor - property);
		while (length > 0U && property[length - 1U] == ' ')
			length--;
		if (*cursor != ':')
			continue;

		/* The value, up to the next declaration. */
		cursor++;
		value = cursor;
		while (*cursor != '\0' && *cursor != ';')
			cursor++;

		/* Only a declaration of the name is wanted; its value replaces an earlier one's. */
		if (length != wanted)
			continue;
		other = strncmp(property, name, length);
		if (other != 0)
			continue;
		wb_buffer_clear(buffer);
		length = svg_without_important(value, (size_t)(cursor - value));
		error = wb_buffer_append(buffer, value, length);
		if (error == 0)
			found = 1;
	}
	wb_buffer_release(&declarations);
	if (!found)
		return NULL;

	/* Succeeded: the value's text. */
	return wb_buffer_string(buffer);
}

/*
 * The size percentages of a clipPath's shapes are of: the viewport (the
 * viewBox, else the width and height) of the nearest svg above it; the sizes
 * given stay when it has none or gives no pixel size.
 */
static void
svg_clip_viewport(
	const struct dom_element *clip,
	float *view_width,
	float *view_height)
{
	struct wb_buffer buffer;
	const struct dom_node *node;
	const struct dom_element *svg;
	const char *text;
	float box[4];
	float size;
	int valid;

	svg = NULL;
	for (node = clip->node.parent; node != NULL; node = node->parent) {
		if (node->type == DOM_ELEMENT && svg_name_is((const struct dom_element *)node, "svg")) {
			svg = (const struct dom_element *)node;
			break;
		}
	}
	if (svg == NULL)
		return;
	if (svg_view_box_read(svg, box) == 1) {
		*view_width = box[2];
		*view_height = box[3];
		return;
	}
	wb_buffer_init(&buffer);
	text = svg_attribute(svg, "width", &buffer);
	if (text != NULL && strchr(text, '%') == NULL) {
		size = svg_length(text, 16.0f, &valid);
		if (valid && size >= 0.0f)
			*view_width = size;
	}
	wb_buffer_release(&buffer);
	wb_buffer_init(&buffer);
	text = svg_attribute(svg, "height", &buffer);
	if (text != NULL && strchr(text, '%') == NULL) {
		size = svg_length(text, 16.0f, &valid);
		if (valid && size >= 0.0f)
			*view_height = size;
	}
	wb_buffer_release(&buffer);
}

/*
 * Finds the shape the clipPath a clip-path url() of an HTML element names
 * gives its border box (width by height pixels): its one rect, circle or
 * ellipse, not turned, as a rectangle with round corners, or else the
 * rectangle around the outlines of its shapes (text or a use leaves the box
 * whole), with around set: what more it clips is page_svg_clip_cover's.  The clipPath's user space is the border box's, zoomed, or the
 * box itself for objectBoundingBox (its transform acts outside that scale).
 * Reports 0 for a url() that names no clipPath, which clips nothing.
 */
int
page_svg_clip_shape(
	void *context,
	const struct dom_element *element,
	const struct vm_string *url,
	float width,
	float height,
	float zoom,
	struct layout_clip_shape *out)
{
	struct svg_matrix base;
	struct svg_matrix local;
	struct svg_matrix matrix;
	struct svg_shape shape;
	const struct dom_node *child;
	const struct dom_element *clip;
	const struct dom_element *only;
	const struct dom_element *element_child;
	struct svg_matrix only_matrix;
	struct svg_style plain;
	struct svg_style only_style;
	struct css_engine *css;
	const struct css_style *kept;
	float saved_width;
	float saved_height;
	float bounds[4];
	size_t index;
	int shapes;
	int whole;
	int hidden;
	int error;

	memset(out, 0, sizeof(*out));
	if (!svg_clip_matrix(context, element, url, width, height, zoom, &clip, &css, &base))
		return 0;

	/* The rectangle around the outlines of its shapes (percentages of the border box). */
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	svg_view_width = width;
	svg_view_height = height;
	svg_clip_viewport(clip, &svg_view_width, &svg_view_height);
	shapes = 0;
	whole = 0;
	only = NULL;
	memset(&only_matrix, 0, sizeof(only_matrix));
	memset(&only_style, 0, sizeof(only_style));
	memset(bounds, 0, sizeof(bounds));
	error = 0;
	for (child = clip->node.first_child; child != NULL && error == 0 && !whole; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element_child = (const struct dom_element *)child;

		/* The lengths of its computed style, when the page styles it; one that is not shown clips with nothing. */
		memset(&plain, 0, sizeof(plain));
		plain.font_size = 16.0f;
		hidden = 0;
		svg_style_read(element_child, &plain, &hidden, 0);
		kept = NULL;
		if (css != NULL)
			kept = css_engine_kept_style(css, element_child);
		if (kept != NULL)
			svg_css_apply(&plain, element_child->node.document, kept, &hidden);
		if (hidden || plain.invisible)
			continue;

		/* Text and a use are not outlined here: they leave the box whole. */
		if (svg_name_is(element_child, "text") || svg_name_is(element_child, "use")) {
			whole = 1;
			continue;
		}
		if (!svg_name_is(element_child, "rect") && !svg_name_is(element_child, "circle") && !svg_name_is(element_child, "ellipse") &&
		    !svg_name_is(element_child, "path") && !svg_name_is(element_child, "polygon") && !svg_name_is(element_child, "polyline") &&
		    !svg_name_is(element_child, "line"))
			continue;
		matrix = base;
		if (svg_transform_of(element_child, kept, 16.0f, &local))
			svg_matrix_multiply(&matrix, &base, &local);
		memset(&shape, 0, sizeof(shape));
		error = svg_outline_of(element_child, &matrix, &plain, &shape);
		for (index = 0; index < shape.count; index++) {
			if ((shapes == 0 && index == 0U) || shape.points[index].x < bounds[0])
				bounds[0] = shape.points[index].x;
			if ((shapes == 0 && index == 0U) || shape.points[index].y < bounds[1])
				bounds[1] = shape.points[index].y;
			if ((shapes == 0 && index == 0U) || shape.points[index].x > bounds[2])
				bounds[2] = shape.points[index].x;
			if ((shapes == 0 && index == 0U) || shape.points[index].y > bounds[3])
				bounds[3] = shape.points[index].y;
		}
		if (shape.count != 0U) {
			if (shapes == 0) {
				only = element_child;
				only_matrix = matrix;
				only_style = plain;
			}
			shapes++;
		}
		free(shape.points);
	}
	/* A shape that cannot be read, or text or a use, leaves the box whole; no shape clips all of it. */
	if (error != 0 || whole) {
		out->width = width;
		out->height = height;
		out->around = 1;
	} else if (shapes != 0) {
		out->x = bounds[0];
		out->y = bounds[1];
		out->width = bounds[2] - bounds[0];
		out->height = bounds[3] - bounds[1];

		/* Only one rect, circle or ellipse that is not turned is the rectangle and its corners alone. */
		out->around = shapes != 1 || only_matrix.b != 0.0f || only_matrix.c != 0.0f ||
		    (!svg_name_is(only, "rect") && !svg_name_is(only, "circle") && !svg_name_is(only, "ellipse"));

		/* The one shape's corners, when it is not turned: an ellipse's are half its size, a rect's its radii (in the same percentages' basis). */
		if (shapes == 1 && only_matrix.b == 0.0f && only_matrix.c == 0.0f) {
			if (svg_name_is(only, "circle") || svg_name_is(only, "ellipse")) {
				out->radius[0][0] = out->width / 2.0f;
				out->radius[0][1] = out->height / 2.0f;
			} else if (svg_name_is(only, "rect")) {
				out->radius[0][0] = svg_geometry_of(only, &only_style, SVG_GEOMETRY_RX, -1.0f);
				out->radius[0][1] = svg_geometry_of(only, &only_style, SVG_GEOMETRY_RY, -1.0f);
				if (out->radius[0][0] < 0.0f)
					out->radius[0][0] = out->radius[0][1];
				if (out->radius[0][1] < 0.0f)
					out->radius[0][1] = out->radius[0][0];
				out->radius[0][0] = fminf(fmaxf(out->radius[0][0], 0.0f) * fabsf(only_matrix.a), out->width / 2.0f);
				out->radius[0][1] = fminf(fmaxf(out->radius[0][1], 0.0f) * fabsf(only_matrix.d), out->height / 2.0f);
			}
			for (index = 1; index < 4U; index++) {
				out->radius[index][0] = out->radius[0][0];
				out->radius[index][1] = out->radius[0][1];
			}
		}
	}
	svg_view_width = saved_width;
	svg_view_height = saved_height;
	return 1;
}

/*
 * Finds the <clipPath> a clip-path url() of an element names, for a border box width by height pixels: its element, the
 * style engine of its document (NULL without one) and the matrix from its user space to the border box, which is the
 * zoomed box's or the box itself as the unit square for objectBoundingBox, then its transform.  0 for a url() that
 * names no <clipPath> or one that is not displayed, which clips nothing.
 */
static int
svg_clip_matrix(
	void *context,
	const struct dom_element *element,
	const struct vm_string *url,
	float width,
	float height,
	float zoom,
	const struct dom_element **clip_out,
	struct css_engine **css_out,
	struct svg_matrix *base)
{
	char reference[SVG_REF_MAX];
	struct wb_buffer buffer;
	struct svg_matrix bbox;
	struct svg_matrix local;
	const struct dom_node *top;
	const struct dom_node *up;
	const struct dom_element *clip;
	struct page *page;
	struct css_engine *css;
	const struct css_style *kept;
	const char *text;
	int units;

	/* The clipPath of that id in the element's document. */
	page = (struct page *)context;
	svg_ref_from_atom(reference, element->node.document, url);
	top = &element->node;
	while (top->parent != NULL)
		top = top->parent;
	clip = svg_find_id(top, reference, 0);
	if (clip == NULL || !svg_name_is(clip, "clipPath"))
		return 0;

	/* Uses the style engine of the document that owns the clipPath element. */
	css = NULL;
	if (page != NULL && clip->node.document == page->document)
		css = page->css;
	else if (clip->node.document != NULL)
		css = bind_style_context_current(clip->node.document->view);

	/* One that is under display: none, or has it itself, clips nothing. */
	for (up = &clip->node; css != NULL && up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		kept = css_engine_kept_style(css, (const struct dom_element *)up);
		if (kept != NULL && kept->display == CSS_DISPLAY_NONE)
			return 0;
	}

	/* Its user space: the border box's, or the box itself as the unit square, then its transform. */
	memset(base, 0, sizeof(*base));
	base->a = zoom;
	base->d = zoom;
	units = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(clip, "clipPathUnits", &buffer);
	if (text != NULL && strcmp(text, "objectBoundingBox") == 0) {
		units = 1;
		memset(&bbox, 0, sizeof(bbox));
		bbox.a = width;
		bbox.d = height;
		*base = bbox;
	}
	wb_buffer_release(&buffer);

	/* Applies the clipPath's CSS or attribute transform. */
	kept = NULL;
	if (css != NULL)
		kept = css_engine_kept_style(css, clip);
	if (svg_transform_of(clip, kept, 16.0f, &local)) {
		/* The transform acts outside the unit square's scale to the box. */
		if (units)
			svg_matrix_multiply(base, &local, &bbox);
		else
			svg_matrix_multiply(base, base, &local);
	}

	/* Succeeded: the clipPath and its user space. */
	*clip_out = clip;
	*css_out = css;
	return 1;
}

/*
 * Makes the outline of the clipPath a clip-path url() of an HTML element names, for layout_tree.clip_outline, when it
 * shows one path, polygon or polyline and nothing else: polylines in layout pixels from the box's border box's top
 * left, and the fill rule its clip-rule gives.  A clipPath with a clip-path of its own, or whose one child has one,
 * and one that shows anything else is left to page_svg_clip_cover (*found is 0 and no lines).  A path's data is
 * read up to its first error.  Returns 0 or ENOMEM.
 */
int
page_svg_clip_outline(
	void *context,
	const struct dom_element *element,
	const struct vm_string *url,
	float width,
	float height,
	float zoom,
	struct vec_lines *lines,
	int *evenodd,
	int *found)
{
	struct svg_matrix base;
	struct svg_matrix local;
	struct svg_matrix matrix;
	struct svg_style inherited;
	struct svg_style plain;
	struct svg_style only_style;
	const struct dom_node *child;
	const struct dom_element *clip;
	const struct dom_element *only;
	const struct dom_element *element_child;
	struct css_engine *css;
	const struct css_style *kept;
	const struct css_style *only_kept;
	float saved_width;
	float saved_height;
	int hidden;
	int left;
	int error;

	*found = 0;
	*evenodd = 0;
	if (zoom <= 0.0f || !svg_clip_matrix(context, element, url, width, height, zoom, &clip, &css, &base))
		return 0;

	/* A clipPath that is clipped itself is drawn with what clips it. */
	kept = NULL;
	if (css != NULL)
		kept = css_engine_kept_style(css, clip);
	if (svg_clip_clipped(clip, kept))
		return 0;

	/* The clip-rule its children inherit, when the page gives them no computed style. */
	memset(&inherited, 0, sizeof(inherited));
	inherited.font_size = 16.0f;
	hidden = 0;
	svg_style_read(clip, &inherited, &hidden, 0);

	/* Percentages are of the border box, or of the viewport of an svg that holds the clipPath. */
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	svg_view_width = width / zoom;
	svg_view_height = height / zoom;
	svg_clip_viewport(clip, &svg_view_width, &svg_view_height);

	/* The one shape shown; anything else shown beside it leaves the clipPath to be drawn. */
	only = NULL;
	only_kept = NULL;
	memset(&only_style, 0, sizeof(only_style));
	left = 0;
	for (child = clip->node.first_child; child != NULL && !left; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element_child = (const struct dom_element *)child;

		/* One that is not shown clips with nothing. */
		memset(&plain, 0, sizeof(plain));
		plain.font_size = 16.0f;
		plain.clip_rule = inherited.clip_rule;
		hidden = 0;
		svg_style_read(element_child, &plain, &hidden, 0);
		kept = NULL;
		if (css != NULL)
			kept = css_engine_kept_style(css, element_child);
		if (kept != NULL)
			svg_css_apply(&plain, element_child->node.document, kept, &hidden);
		if (hidden || plain.invisible)
			continue;

		/* A second shape, or one of another kind, or text or a use is drawn, not outlined. */
		if (svg_name_is(element_child, "path") || svg_name_is(element_child, "polygon") || svg_name_is(element_child, "polyline")) {
			left = only != NULL || svg_clip_clipped(element_child, kept);
			only = element_child;
			only_kept = kept;
			only_style = plain;
		} else {
			left = svg_name_is(element_child, "rect") || svg_name_is(element_child, "circle") || svg_name_is(element_child, "ellipse") ||
			    svg_name_is(element_child, "line") || svg_name_is(element_child, "text") || svg_name_is(element_child, "use");
		}
	}

	/* Its polylines, through its transform and the clipPath's. */
	error = 0;
	if (!left && only != NULL) {
		matrix = base;
		if (svg_transform_of(only, only_kept, 16.0f, &local))
			svg_matrix_multiply(&matrix, &base, &local);
		error = svg_clip_lines(only, &matrix, &only_style, lines);
	}
	svg_view_width = saved_width;
	svg_view_height = saved_height;

	/* One that cannot be made is left to be drawn. */
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || lines->vertex_count == 0) {
		vec_lines_reset(lines);
		return 0;
	}
	*evenodd = only_style.clip_rule == SVG_EVENODD;
	*found = 1;

	/* Succeeded: the outline is made. */
	return 0;
}

/* Tells whether an element of a clipPath has a clip-path of its own (by its computed style, else its attribute). */
static int
svg_clip_clipped(
	const struct dom_element *element,
	const struct css_style *kept)
{
	struct wb_buffer buffer;
	const char *text;
	int clipped;

	if (kept != NULL)
		return kept->clip_url != NULL || kept->clip_shape != NULL;
	wb_buffer_init(&buffer);
	text = svg_attribute(element, "clip-path", &buffer);
	clipped = text != NULL && strncmp(text, "none", 4) != 0;
	wb_buffer_release(&buffer);

	/* Succeeded: whether it is clipped. */
	return clipped;
}

/*
 * Makes the polylines of a path, polygon or polyline through a matrix: a path's curves flattened as finely as a
 * clip-path's path() is.  Returns 0 or the error met.
 */
static int
svg_clip_lines(
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	struct vec_lines *lines)
{
	struct wb_buffer buffer;
	struct svg_shape shape;
	struct vec_matrix placed;
	struct vec_path_view view;
	struct vec_path path;
	const char *text;
	size_t index;
	int complete;
	int error;

	if (svg_name_is(element, "path")) {
		placed.a = matrix->a;
		placed.b = matrix->b;
		placed.c = matrix->c;
		placed.d = matrix->d;
		placed.e = matrix->e;
		placed.f = matrix->f;
		vec_path_init(&path);
		error = 0;
		wb_buffer_init(&buffer);
		text = svg_attribute(element, "d", &buffer);
		if (text != NULL)
			error = svg_path_data_parse(text, &path, &complete);
		wb_buffer_release(&buffer);
		if (error == 0) {
			vec_path_view_of(&path, &view);
			error = vec_flatten(&view, &placed, 0.1f, lines);
		}
		vec_path_release(&path);
		return error;
	}

	/* A polygon's or a polyline's points, already through the matrix; an open one is filled as closed. */
	memset(&shape, 0, sizeof(shape));
	error = svg_outline_of(element, matrix, style, &shape);
	for (index = 0; index < shape.count && error == 0; index++) {
		if (index == 0U || shape.points[index].begin)
			error = vec_lines_begin(lines, shape.points[index].x, shape.points[index].y, 0U);
		else
			error = vec_lines_add(lines, shape.points[index].x, shape.points[index].y, 0U);
	}
	if (error == 0 && shape.count != 0U)
		vec_lines_close(lines);
	free(shape.points);

	/* Succeeded or failed: the error met. */
	return error;
}

/*
 * Draws what of an area of an element's box the clipPath a clip-path url()
 * names shows, for layout_tree.clip_cover: its shapes, text and uses as a
 * clip path draws them, into pixels (pixel_width by pixel_height over area:
 * x, y, width, height from the box's border box's top left), white with the
 * coverage in the alpha.  Returns 0, ENOTSUP for a clipPath that has a
 * clip-path of its own (the rectangle stands), EINVAL or ENOMEM.
 */
int
page_svg_clip_cover(
	void *context,
	const struct dom_element *element,
	const struct vm_string *url,
	float width,
	float height,
	float zoom,
	const float area[4],
	int pixel_width,
	int pixel_height,
	uint32_t *pixels)
{
	char reference[SVG_REF_MAX];
	struct wb_buffer buffer;
	struct svg_canvas canvas;
	struct svg_run run;
	struct svg_style plain;
	struct svg_matrix matrix;
	struct svg_matrix placed;
	struct svg_matrix unit;
	struct svg_matrix local;
	const struct dom_node *top;
	const struct dom_element *clip;
	const struct css_style *computed;
	const struct css_style *kept;
	const struct css_style *root_style;
	struct css_style *copy;
	struct page *page;
	struct css_engine *css;
	const char *text;
	float saved_width;
	float saved_height;
	float across;
	float down;
	float alpha;
	size_t index;
	size_t count;
	int boxed;
	int error;

	/* An area or a box of no size has nothing to draw. */
	if (pixel_width < 1 || pixel_height < 1 || area[2] <= 0.0f || area[3] <= 0.0f || zoom <= 0.0f)
		return EINVAL;

	/* The clipPath of that id in the element's document, as page_svg_clip_shape finds it. */
	page = (struct page *)context;
	svg_ref_from_atom(reference, element->node.document, url);
	top = &element->node;
	while (top->parent != NULL)
		top = top->parent;
	clip = svg_find_id(top, reference, 0);
	if (clip == NULL || !svg_name_is(clip, "clipPath"))
		return EINVAL;

	/* The styles of its document's engine, worked out from the box's element down. */
	css = NULL;
	if (page != NULL && element->node.document == page->document)
		css = page->css;
	else if (element->node.document != NULL)
		css = bind_style_context_current(element->node.document->view);
	root_style = NULL;
	if (css != NULL)
		root_style = css_engine_kept_style(css, element);

	/* The canvas of the area's pixels, drawn with the page's fonts and the document's web fonts. */
	memset(&run, 0, sizeof(run));
	run.page = page;
	if (page != NULL)
		run.text = &page->text;
	run.font_scope = element->node.document->font_scope;
	canvas.run = &run;
	canvas.width = pixel_width;
	canvas.height = pixel_height;
	canvas.top = pixel_height;
	canvas.bottom = 0;
	canvas.left = pixel_width;
	canvas.right = 0;
	canvas.sink = &svg_sink_cpu;
	canvas.record = NULL;
	canvas.frame = 0;
	canvas.pixels = calloc((size_t)pixel_width * (size_t)pixel_height * 4U, sizeof(float));
	canvas.coverage = calloc((size_t)pixel_width + 2U, sizeof(float));
	if (canvas.pixels == NULL || canvas.coverage == NULL) {
		free(canvas.pixels);
		free(canvas.coverage);
		return ENOMEM;
	}
	if (root_style != NULL) {
		run.css = css;
		run.root = element;
		run.root_style = root_style;
		run.scratch = malloc(2U * sizeof(*run.scratch));
	}

	/* The user units are CSS pixels from the border box's top left, which the area puts in the pixels. */
	across = (float)pixel_width / area[2];
	down = (float)pixel_height / area[3];
	matrix.a = zoom * across;
	matrix.b = 0.0f;
	matrix.c = 0.0f;
	matrix.d = zoom * down;
	matrix.e = -area[0] * across;
	matrix.f = -area[1] * down;

	/* Percentages are of the border box, or of the viewport of an svg that holds the clipPath. */
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	svg_view_width = width / zoom;
	svg_view_height = height / zoom;
	svg_clip_viewport(clip, &svg_view_width, &svg_view_height);

	/* The clipPath's content drawn from initial values, its transform and the box's units as it says. */
	memset(&plain, 0, sizeof(plain));
	plain.fill = 0xffffffffU;
	plain.fill_opacity = 1.0f;
	plain.opacity = 1.0f;
	plain.rule = SVG_NONZERO;
	plain.clip_rule = SVG_NONZERO;
	plain.stroke_none = 1;
	plain.stroke_width = 1.0f;
	plain.stroke_opacity = 1.0f;
	run.clips[0] = clip;
	run.clip_count = 1;
	svg_content_start(&run, clip, &plain);
	copy = NULL;
	kept = NULL;
	computed = plain.css != NULL ? plain.css : svg_css_of(&run, clip, NULL, &copy, &kept);
	placed = matrix;
	if (svg_transform_of(clip, computed, plain.font_size, &local))
		svg_matrix_multiply(&placed, &placed, &local);
	wb_buffer_init(&buffer);
	text = svg_attribute(clip, "clipPathUnits", &buffer);
	boxed = text != NULL && strcmp(text, "objectBoundingBox") == 0;
	wb_buffer_release(&buffer);
	if (boxed) {
		unit.a = width / zoom;
		unit.b = 0.0f;
		unit.c = 0.0f;
		unit.d = height / zoom;
		unit.e = 0.0f;
		unit.f = 0.0f;
		svg_matrix_multiply(&placed, &placed, &unit);
	}
	error = svg_effect_of(&run, clip, computed, "clip-path", "clipPath") != NULL ? ENOTSUP : 0;
	free(copy);
	svg_style_clip(&run, &plain);
	if (error == 0)
		error = svg_walk(&canvas, &clip->node, &placed, &plain, 1);

	/* What was drawn is the coverage. */
	if (error == 0) {
		count = (size_t)pixel_width * (size_t)pixel_height;
		for (index = 0; index < count; index++) {
			alpha = canvas.pixels[index * 4U + 3U];
			alpha = alpha < 0.0f ? 0.0f : alpha > 1.0f ? 1.0f : alpha;
			pixels[index] = ((uint32_t)(alpha * 255.0f + 0.5f) << 24) | 0x00ffffffU;
		}
	}

	/* The viewport, the canvas, the tiles and the layers kept for the next one go. */
	svg_view_width = saved_width;
	svg_view_height = saved_height;
	free(run.scratch);
	run.scratch = NULL;
	svg_tiles_free(&run);
	while (run.spare_count > 0) {
		run.spare_count--;
		free(run.spare_pixels[run.spare_count]);
		free(run.spare_coverage[run.spare_count]);
	}
	free(canvas.pixels);
	free(canvas.coverage);
	return error;
}

/*
 * The CPU sink's apart: a transparent canvas of the size of another.  Its pixels are made when it is first drawn on
 * (svg_cpu_ready): a layer that only holds other layers has none while they are drawn.
 */
static int
svg_cpu_apart(
	struct svg_canvas *canvas,
	const struct svg_canvas *model)
{
	/* The model's size and where it draws, with nothing drawn. */
	canvas->width = model->width;
	canvas->height = model->height;
	canvas->run = model->run;
	canvas->sink = model->sink;
	canvas->record = model->record;
	canvas->frame = model->frame;
	canvas->top = model->height;
	canvas->bottom = 0;
	canvas->left = model->width;
	canvas->right = 0;
	canvas->pixels = NULL;
	canvas->coverage = NULL;

	/* Succeeded: the canvas is empty. */
	return 0;
}

/* Makes the transparent pixels and the coverage row of a canvas that has none, from a layer let go when there is one. */
static int
svg_cpu_ready(
	struct svg_canvas *canvas)
{
	/* The canvas was drawn on before. */
	if (canvas->pixels != NULL)
		return 0;

	/* The pixels of a layer let go, which are all of the picture's size and cleared. */
	if (canvas->run->spare_count > 0) {
		canvas->run->spare_count--;
		canvas->pixels = canvas->run->spare_pixels[canvas->run->spare_count];
		canvas->coverage = canvas->run->spare_coverage[canvas->run->spare_count];
		return 0;
	}

	/* Or new ones. */
	canvas->pixels = calloc((size_t)canvas->width * (size_t)canvas->height * 4U, sizeof(float));
	canvas->coverage = calloc((size_t)canvas->width + 2U, sizeof(float));
	if (canvas->pixels == NULL || canvas->coverage == NULL) {
		free(canvas->pixels);
		free(canvas->coverage);
		canvas->pixels = NULL;
		canvas->coverage = NULL;
		return ENOMEM;
	}

	/* Succeeded: the canvas can be drawn on. */
	return 0;
}

/* The CPU sink's drop: lets a layer's pixels go, kept for the next layer (with what was drawn cleared) when there is room. */
static void
svg_cpu_drop(
	struct svg_canvas *layer)
{
	struct svg_run *run;
	int row;

	run = layer->run;
	if (layer->pixels != NULL && run->spare_count < SVG_SPARES) {
		for (row = layer->top; row < layer->bottom; row++)
			memset(&layer->pixels[((size_t)row * (size_t)layer->width + (size_t)layer->left) * 4U], 0,
			    (size_t)(layer->right - layer->left) * 4U * sizeof(float));
		run->spare_pixels[run->spare_count] = layer->pixels;
		run->spare_coverage[run->spare_count] = layer->coverage;
		run->spare_count++;
	} else {
		free(layer->pixels);
		free(layer->coverage);
	}
	layer->pixels = NULL;
	layer->coverage = NULL;
}

/* Grows an array of elements to hold at least needed of them (doubling); ENOMEM when it cannot. */
static int
svg_record_grow(
	void **array,
	size_t *capacity,
	size_t needed,
	size_t element)
{
	void *grown;
	size_t size;

	if (needed <= *capacity)
		return 0;
	size = *capacity != 0U ? *capacity : 8U;
	while (size < needed)
		size *= 2U;
	grown = realloc(*array, size * element);
	if (grown == NULL)
		return ENOMEM;
	*array = grown;
	*capacity = size;
	return 0;
}

/* Lets the shapes from the index on go, with their points and subpath starts (the last ones made). */
static void
svg_record_cut(
	struct svg_record *record,
	size_t first)
{
	if (first >= record->shape_count)
		return;
	record->point_count = record->shapes[first].first_point;
	record->start_count = record->shapes[first].first_start;
	record->shape_count = first;
}

/* Whether the pixels any two of the shapes may cover are shared. */
static int
svg_record_overlap(
	const struct svg_rshape *shapes,
	size_t count)
{
	size_t first;
	size_t second;

	for (first = 0; first < count; first++) {
		for (second = first + 1U; second < count; second++) {
			if (shapes[first].left < shapes[second].right && shapes[second].left < shapes[first].right &&
			    shapes[first].top < shapes[second].bottom && shapes[second].top < shapes[first].bottom)
				return 1;
		}
	}
	return 0;
}

/*
 * Folds an opacity into the alpha of the shapes from the index on, the
 * layer or picture they make being composited with it: possible for one
 * shape, or for a few whose pixels do not meet (so that no pixel has two of
 * them to composite first).
 *
 * Returns 0, or ECANCELED with ineligible set when the shapes cannot be
 * recorded so.
 */
static int
svg_record_fade(
	struct svg_record *record,
	size_t first,
	float opacity)
{
	size_t count;
	size_t index;

	if (!(opacity > 0.0f)) {
		svg_record_cut(record, first);
		return 0;
	}
	count = record->shape_count - first;
	if (opacity >= 1.0f || count == 0U)
		return 0;
	if (count > 1U && (count > PAGE_SVG_FOLD_MAX || svg_record_overlap(&record->shapes[first], count))) {
		record->ineligible = 1;
		return ECANCELED;
	}
	for (index = first; index < record->shape_count; index++)
		record->shapes[index].alpha *= opacity;
	return 0;
}

/* The recording sink's fill: puts a single-color shape, its extent and its subpaths among the record's. */
static int
svg_record_fill(
	struct svg_canvas *canvas,
	const struct svg_shape *shape,
	uint32_t color,
	float alpha,
	enum svg_rule rule,
	const struct svg_source *source)
{
	struct svg_record *record;
	struct svg_rshape *added;
	size_t first;
	size_t last;
	size_t point;
	size_t next;
	size_t index;
	uint32_t starts;
	float x_min;
	float x_max;
	float y_min;
	float y_max;
	float shape_alpha;
	int edges;

	record = canvas->record;
	if (record->ineligible)
		return ECANCELED;

	/* A gradient or an image paints per pixel from its source. */
	if (source != NULL) {
		record->ineligible = 1;
		return ECANCELED;
	}

	/* Nothing seen: a transparent color or alpha. */
	if ((color >> 24) == 0U || !(alpha > 0.0f))
		return 0;

	/* A page's svg cannot be trusted to give points that a pixel's coordinate comes of. */
	for (index = 0; index < shape->count; index++) {
		if (!isfinite(shape->points[index].x) || !isfinite(shape->points[index].y)) {
			record->ineligible = 1;
			return ECANCELED;
		}
	}

	/* The extent: the edges the scan crosses (the horizontal ones are not), clamped to the picture. */
	x_min = 1.0e30f;
	x_max = -1.0e30f;
	y_min = 1.0e30f;
	y_max = -1.0e30f;
	edges = 0;
	starts = 0;
	first = 0;
	while (first < shape->count) {
		last = first + 1U;
		while (last < shape->count && !shape->points[last].begin)
			last++;
		starts++;
		for (point = first; point < last; point++) {
			next = point + 1U;
			if (next >= last)
				next = first;
			if (shape->points[point].y == shape->points[next].y)
				continue;
			edges = 1;
			if (shape->points[point].x < x_min)
				x_min = shape->points[point].x;
			if (shape->points[next].x < x_min)
				x_min = shape->points[next].x;
			if (shape->points[point].x > x_max)
				x_max = shape->points[point].x;
			if (shape->points[next].x > x_max)
				x_max = shape->points[next].x;
			if (shape->points[point].y < y_min)
				y_min = shape->points[point].y;
			if (shape->points[next].y < y_min)
				y_min = shape->points[next].y;
			if (shape->points[point].y > y_max)
				y_max = shape->points[point].y;
			if (shape->points[next].y > y_max)
				y_max = shape->points[next].y;
		}
		first = last;
	}
	if (!edges)
		return 0;
	if (x_min < 0.0f)
		x_min = 0.0f;
	if (x_max > (float)record->width)
		x_max = (float)record->width;
	if (y_min < 0.0f)
		y_min = 0.0f;
	if (y_max > (float)record->height)
		y_max = (float)record->height;
	if (!(x_min < x_max) || !(y_min < y_max))
		return 0;

	/* What a picture holds. */
	if (record->shape_count >= PAGE_SVG_SHAPES_MAX || shape->count > PAGE_SVG_POINTS_MAX - record->point_count) {
		record->ineligible = 1;
		return ECANCELED;
	}
	if (svg_record_grow((void **)&record->shapes, &record->shape_capacity, record->shape_count + 1U, sizeof(*record->shapes)) != 0 ||
	    svg_record_grow((void **)&record->points, &record->point_capacity, (record->point_count + shape->count) * 2U, sizeof(*record->points)) != 0 ||
	    svg_record_grow((void **)&record->starts, &record->start_capacity, record->start_count + starts, sizeof(*record->starts)) != 0) {
		record->error = 1;
		return ENOMEM;
	}

	/* The shape, drawn in order. */
	shape_alpha = (float)(color >> 24) / 255.0f * alpha;
	if (shape_alpha > 1.0f)
		shape_alpha = 1.0f;
	added = &record->shapes[record->shape_count];
	added->first_point = record->point_count;
	added->first_start = record->start_count;
	added->point_count = (uint32_t)shape->count;
	added->start_count = starts;
	added->evenodd = rule == SVG_EVENODD;
	added->color = color & 0x00ffffffU;
	added->alpha = shape_alpha;
	added->frame = canvas->frame;
	added->left = (int)floorf(x_min);
	added->right = (int)ceilf(x_max);
	added->top = (int)floorf(y_min);
	added->bottom = (int)ceilf(y_max);
	starts = 0;
	for (index = 0; index < shape->count; index++) {
		record->points[(record->point_count + index) * 2U] = shape->points[index].x;
		record->points[(record->point_count + index) * 2U + 1U] = shape->points[index].y;
		if (index == 0U || shape->points[index].begin)
			record->starts[record->start_count + starts++] = (uint32_t)index;
	}
	record->point_count += shape->count;
	record->start_count += starts;
	record->shape_count++;
	return 0;
}

/* The recording sink's apart: opens a layer (it has no pixels), and the frame it holds the shapes drawn on it in. */
static int
svg_record_apart(
	struct svg_canvas *layer,
	const struct svg_canvas *model)
{
	struct svg_record *record;

	layer->width = model->width;
	layer->height = model->height;
	layer->run = model->run;
	layer->sink = model->sink;
	layer->record = model->record;
	layer->top = model->height;
	layer->bottom = 0;
	layer->left = model->width;
	layer->right = 0;
	layer->pixels = NULL;
	layer->coverage = NULL;
	layer->frame = -1;
	record = model->record;
	if (record->ineligible)
		return ECANCELED;
	if (record->open_count > SVG_RECORD_LAYERS) {
		record->ineligible = 1;
		return ECANCELED;
	}
	if (svg_record_grow((void **)&record->frames, &record->frame_capacity, record->frame_count + 1U, sizeof(*record->frames)) != 0) {
		record->error = 1;
		return ENOMEM;
	}
	record->frames[record->frame_count].first = record->shape_count;
	record->frames[record->frame_count].open = 1;
	layer->frame = (int)record->frame_count;
	record->frame_count++;
	record->open_count++;
	return 0;
}

/* The recording sink's join: the layer's shapes become the canvas's, the opacity folded into their alpha. */
static int
svg_record_join(
	struct svg_canvas *canvas,
	const struct svg_canvas *layer,
	const struct svg_canvas *mask,
	float opacity,
	int blend)
{
	struct svg_record *record;
	size_t first;
	size_t index;
	int error;

	record = canvas->record;
	if (record->ineligible)
		return ECANCELED;

	/* A clip or a blend is not recorded. */
	if (mask != NULL || blend != 0) {
		record->ineligible = 1;
		return ECANCELED;
	}
	if (layer->frame <= 0 || (size_t)layer->frame >= record->frame_count || !record->frames[layer->frame].open) {
		record->ineligible = 1;
		return ECANCELED;
	}
	first = record->frames[layer->frame].first;
	error = svg_record_fade(record, first, opacity);
	if (error != 0)
		return error;
	for (index = first; index < record->shape_count; index++)
		record->shapes[index].frame = canvas->frame;
	record->frames[layer->frame].open = 0;
	record->open_count--;
	return 0;
}

/* The recording sink's drop: closes a layer, and lets the shapes of one not joined go, and the closed layers at the end of the stack. */
static void
svg_record_drop(
	struct svg_canvas *layer)
{
	struct svg_record *record;

	record = layer->record;
	if (record != NULL && layer->frame > 0 && (size_t)layer->frame < record->frame_count && record->frames[layer->frame].open) {
		svg_record_cut(record, record->frames[layer->frame].first);
		record->frames[layer->frame].open = 0;
		record->open_count--;
	}
	layer->frame = -1;
	while (record != NULL && record->frame_count > 1U && !record->frames[record->frame_count - 1U].open)
		record->frame_count--;
}

/* Lets what a record holds go (a picture takes the points and starts it keeps). */
static void
svg_record_free(
	struct svg_record *record)
{
	free(record->shapes);
	free(record->points);
	free(record->starts);
	free(record->frames);
}

/* The key of a shape: its extent, rule, points and subpath starts, not its color (FNV-1a). */
static uint64_t
svg_record_key(
	const struct page_svg_shape *shape)
{
	uint64_t hash;
	int extent[4];

	extent[0] = shape->left;
	extent[1] = shape->top;
	extent[2] = shape->right;
	extent[3] = shape->bottom;
	hash = 14695981039346656037ULL;
	hash = svg_hash_bytes(hash, extent, sizeof(extent));
	hash = svg_hash_bytes(hash, &shape->outline.evenodd, sizeof(shape->outline.evenodd));
	hash = svg_hash_bytes(hash, &shape->outline.point_count, sizeof(shape->outline.point_count));
	hash = svg_hash_bytes(hash, shape->outline.points, (size_t)shape->outline.point_count * 2U * sizeof(float));
	hash = svg_hash_bytes(hash, shape->outline.starts, (size_t)shape->outline.subpath_count * sizeof(uint32_t));
	return hash;
}

/*
 * Records an inline svg as page_svg_render draws it at a width and height:
 * the same walk, its fills going to the record instead of to pixels.
 *
 * Returns 0 and the picture, ENOTSUP when the svg cannot be recorded (the
 * caller draws it with page_svg_render), EINVAL for an svg with no area, or
 * ENOMEM.
 */
int
page_svg_record(
	const struct dom_element *svg,
	int width,
	int height,
	const struct page_svg_paint *paint,
	struct page_svg_picture **picture)
{
	struct svg_canvas canvas;
	struct svg_run run;
	struct svg_frame frame;
	struct svg_matrix clip_matrix;
	struct svg_style style;
	struct svg_record record;
	struct svg_canvas root_layer;
	struct svg_canvas root_mask;
	const struct dom_element *root_clip;
	struct page_svg_picture *made;
	struct page_svg_shape *shapes;
	uint64_t area;
	uint64_t limit;
	size_t index;
	size_t count;
	float root_opacity;
	float device_scale;
	float css_width;
	float css_height;
	float saved_width;
	float saved_height;
	uint32_t alpha_byte;
	int root_unknown;
	int error;

	*picture = NULL;
	error = svg_size(svg, width, height, 0, 0, paint, &frame);
	if (error != 0)
		return error;
	svg_view_width = frame.view_width;
	svg_view_height = frame.view_height;

	memset(&record, 0, sizeof(record));
	record.width = frame.pixel_width;
	record.height = frame.pixel_height;
	record.frames = malloc(sizeof(*record.frames));
	if (record.frames == NULL)
		return ENOMEM;
	record.frames[0].first = 0;
	record.frames[0].open = 1;
	record.frame_count = 1;
	record.frame_capacity = 1;
	record.open_count = 1;

	/* The same canvas as the drawing's, with no pixels. */
	memset(&run, 0, sizeof(run));
	run.text = paint != NULL ? paint->text : NULL;
	canvas.run = &run;
	canvas.width = frame.pixel_width;
	canvas.height = frame.pixel_height;
	canvas.top = frame.pixel_height;
	canvas.bottom = 0;
	canvas.left = frame.pixel_width;
	canvas.right = 0;
	canvas.pixels = NULL;
	canvas.coverage = NULL;
	canvas.sink = &svg_sink_record;
	canvas.record = &record;
	canvas.frame = 0;
	svg_style_start(svg, paint, 0, &run, &style);
	root_opacity = style.opacity;
	style.opacity = 1.0f;
	error = 0;
	if (!svg_draws_nothing(svg) && root_opacity > 0.0f) {
		run.root = svg;
		root_clip = NULL;
		if (svg->node.document != NULL && svg->node.parent == &svg->node.document->node)
			root_clip = svg_effect_of(&run, svg, style.css, "clip-path", "clipPath");
		if (root_clip != NULL && svg_layers_allowed(&canvas, 2)) {
			device_scale = paint != NULL && paint->page != NULL && paint->page->device_scale > 0.0 ? (float)paint->page->device_scale : 1.0f;
			css_width = width > 0 && height > 0 ? frame.shown_width / device_scale : frame.shown_width;
			css_height = width > 0 && height > 0 ? frame.shown_height / device_scale : frame.shown_height;
			if (!(css_width > 0.0f))
				css_width = (float)frame.pixel_width;
			if (!(css_height > 0.0f))
				css_height = (float)frame.pixel_height;
			clip_matrix.a = (float)frame.pixel_width / css_width;
			clip_matrix.b = 0.0f;
			clip_matrix.c = 0.0f;
			clip_matrix.d = (float)frame.pixel_height / css_height;
			clip_matrix.e = 0.0f;
			clip_matrix.f = 0.0f;

			error = canvas.sink->apart(&root_layer, &canvas);
			if (error == 0) {
				error = canvas.sink->apart(&root_mask, &canvas);
				if (error != 0)
					canvas.sink->drop(&root_layer);
			}
			if (error == 0) {
				/* Builds the root clip mask first so content that exhausts visit limits does not empty the mask. */
				saved_width = svg_view_width;
				saved_height = svg_view_height;
				svg_view_width = css_width;
				svg_view_height = css_height;
				run.root_clip_box = 1;
				run.root_box[0] = 0.0f;
				run.root_box[1] = 0.0f;
				run.root_box[2] = css_width;
				run.root_box[3] = css_height;
				run.box_unknown = 0;
				error = svg_clip_content(&root_mask, root_clip, svg, &clip_matrix, &style, 0);
				root_unknown = run.box_unknown;
				run.root_clip_box = 0;
				svg_view_width = saved_width;
				svg_view_height = saved_height;
				if (error == 0)
					error = svg_walk(&root_layer, &svg->node, &frame.matrix, &style, 0);
				if (error == 0)
					error = canvas.sink->join(&canvas, &root_layer, root_unknown ? NULL : &root_mask, 1.0f, 0);
				canvas.sink->drop(&root_layer);
				canvas.sink->drop(&root_mask);
			}
		} else {
			error = svg_walk(&canvas, &svg->node, &frame.matrix, &style, 0);
		}
	}
	free(run.scratch);
	run.scratch = NULL;
	svg_tiles_free(&run);

	/* Whether it could be recorded: by the flags, not by what the walk returned. */
	if (record.error || error == ENOMEM) {
		svg_record_free(&record);
		return ENOMEM;
	}
	if (error == 0 && !record.ineligible)
		error = svg_record_fade(&record, 0, root_opacity);
	if (record.ineligible || error != 0) {
		svg_record_free(&record);
		wb_stats_add(WB_STAT_SVG_FALLBACK_COUNT, 1);
		return ENOTSUP;
	}

	/* The pixels the shapes' masks cover must stay a few times the picture's own. */
	area = 0;
	for (index = 0; index < record.shape_count; index++)
		area += (uint64_t)(record.shapes[index].right - record.shapes[index].left) *
		    (uint64_t)(record.shapes[index].bottom - record.shapes[index].top);
	limit = (uint64_t)PAGE_SVG_MASK_AREA_FACTOR * (uint64_t)record.width * (uint64_t)record.height;
	if (limit > PAGE_SVG_MASK_AREA_MAX)
		limit = PAGE_SVG_MASK_AREA_MAX;
	if (area > limit) {
		svg_record_free(&record);
		wb_stats_add(WB_STAT_SVG_FALLBACK_COUNT, 1);
		return ENOTSUP;
	}

	/* The picture: the shapes with their alpha rounded to a byte (one that rounds to none is no shape), and their keys. */
	made = calloc(1, sizeof(*made));
	shapes = calloc(record.shape_count != 0U ? record.shape_count : 1U, sizeof(*shapes));
	if (made == NULL || shapes == NULL) {
		free(made);
		free(shapes);
		svg_record_free(&record);
		return ENOMEM;
	}
	count = 0;
	for (index = 0; index < record.shape_count; index++) {
		const struct svg_rshape *shape;

		shape = &record.shapes[index];
		alpha_byte = (uint32_t)(shape->alpha * 255.0f + 0.5f);
		if (alpha_byte == 0U)
			continue;
		if (alpha_byte > 255U)
			alpha_byte = 255U;
		shapes[count].outline.points = record.points + shape->first_point * 2U;
		shapes[count].outline.starts = record.starts + shape->first_start;
		shapes[count].outline.point_count = shape->point_count;
		shapes[count].outline.subpath_count = shape->start_count;
		shapes[count].outline.evenodd = shape->evenodd;
		shapes[count].color = (alpha_byte << 24) | shape->color;
		shapes[count].clip_count = 0;
		shapes[count].left = shape->left;
		shapes[count].top = shape->top;
		shapes[count].right = shape->right;
		shapes[count].bottom = shape->bottom;
		shapes[count].key = svg_record_key(&shapes[count]);
		count++;
	}
	made->refs = 1;
	made->width = record.width;
	made->height = record.height;
	made->shapes = shapes;
	made->shape_count = count;
	made->points = record.points;
	made->starts = record.starts;
	free(record.shapes);
	free(record.frames);
	*picture = made;
	wb_stats_add(WB_STAT_SVG_RECORD_COUNT, 1);
	return 0;
}

/*
 * Draws what of a foreignObject's box its svg's picture shows: a bitmap of width by height pixels, white, its alpha the
 * share of the box shown.  map takes the svg's user space to the box's pixels (box_width by box_height), and the svg is
 * laid out at svg_width by svg_height.  The clip paths, masks and opacities around the foreignObject cut and fade it,
 * and the shapes painted after it hide it.
 *
 * When there are shapes painted after it, the bitmap is twice as tall: from row height (its front_row) are those shapes
 * alone in their colors, which are painted over the box's colors (the box's alpha staying).  With S those shapes, s
 * their alpha and w the box's white on the drawing where they are black, the share is w / (1 - s), and the box with S
 * over it, laid over the svg's picture, gives what the whole svg drawn as one picture would: S stays on top of the box
 * with no seam for the background to show through, however the two are stretched.
 *
 * Returns 0, or an errno value (EINVAL for an svg or a box with no area).
 */
int
page_svg_cover(
	const struct dom_element *svg,
	const struct dom_element *foreign,
	struct img_bitmap *bitmap,
	int svg_width,
	int svg_height,
	const struct vec_matrix *map,
	float box_width,
	float box_height,
	int width,
	int height,
	const struct page_svg_paint *paint)
{
	struct svg_canvas whole;
	struct svg_canvas shapes;
	struct svg_run run;
	struct svg_frame frame;
	struct svg_matrix matrix;
	struct svg_style style;
	float across;
	float down;
	float cover;
	size_t count;
	size_t index;
	int apart;
	int front;
	int rows;
	int error;

	/* The viewport its percentage lengths are of (the box's size is checked for the map's scale). */
	if (box_width <= 0.0f || box_height <= 0.0f)
		return EINVAL;
	error = svg_size(svg, svg_width, svg_height, 0, 0, paint, &frame);
	if (error != 0)
		return error;
	svg_view_width = frame.view_width;
	svg_view_height = frame.view_height;

	/* The user space to the box's pixels, then to the bitmap's. */
	across = (float)width / box_width;
	down = (float)height / box_height;
	matrix.a = map->a * across;
	matrix.b = map->b * down;
	matrix.c = map->c * across;
	matrix.d = map->d * down;
	matrix.e = map->e * across;
	matrix.f = map->f * down;

	/* The canvas the foreignObject is drawn white on, and the shapes painted after it black. */
	memset(&run, 0, sizeof(run));
	run.text = paint != NULL ? paint->text : NULL;
	run.cover = foreign;
	whole.run = &run;
	whole.width = width;
	whole.height = height;
	whole.top = height;
	whole.bottom = 0;
	whole.left = width;
	whole.right = 0;
	whole.sink = &svg_sink_cpu;
	whole.record = NULL;
	whole.frame = 0;
	whole.pixels = calloc((size_t)width * (size_t)height * 4U, sizeof(float));
	whole.coverage = calloc((size_t)width + 2U, sizeof(float));
	if (whole.pixels == NULL || whole.coverage == NULL) {
		free(whole.pixels);
		free(whole.coverage);
		return ENOMEM;
	}

	/* Both drawings start as the picture's does, the root's opacity being the box's own. */
	svg_style_start(svg, paint, 0, &run, &style);
	style.opacity = 1.0f;

	/* The shapes painted after it alone, in their colors, on a second canvas. */
	apart = 0;
	error = svg_cpu_apart(&shapes, &whole);
	if (error == 0)
		apart = 1;

	/* Its pixels are read for the bitmap even when no shape is drawn. */
	if (error == 0)
		error = svg_cpu_ready(&shapes);
	if (error == 0) {
		run.front = 1;
		error = svg_walk(&shapes, &svg->node, &matrix, &style, 0);
	}

	/* Then the box with them black over it. */
	if (error == 0) {
		run.front = 0;
		run.reached = 0;
		run.visits = 0;
		run.layer_pixels = 0;
		error = svg_walk(&whole, &svg->node, &matrix, &style, 0);
	}

	/* The bitmap, twice as tall when the drawing of the shapes reached any of its pixels. */
	front = 0;
	rows = height;
	if (error == 0) {
		if (shapes.top < shapes.bottom && shapes.left < shapes.right) {
			front = 1;
			rows = height * 2;
		}
		error = img_bitmap_create(bitmap, width, rows);
	}

	/* The mask above, and the shapes painted over the box below it. */
	if (error == 0) {
		if (front)
			bitmap->front_row = height;
		count = (size_t)width * (size_t)height;
		for (index = 0; index < count; index++) {
			cover = svg_cover_share(&whole, &shapes, index);
			bitmap->pixels[index] = ((uint32_t)(cover * 255.0f + 0.5f) << 24) | 0x00ffffffU;
			if (front)
				bitmap->pixels[count + index] = svg_cover_texel(&shapes.pixels[index * 4U]);
		}
	}

	/* The canvases, the tiles and the layers kept for the next one go. */
	free(run.scratch);
	run.scratch = NULL;
	svg_tiles_free(&run);
	if (apart)
		svg_cpu_drop(&shapes);
	while (run.spare_count > 0) {
		run.spare_count--;
		free(run.spare_pixels[run.spare_count]);
		free(run.spare_coverage[run.spare_count]);
	}
	free(whole.pixels);
	free(whole.coverage);

	/* The bitmap has the cover, unless a drawing or the bitmap failed. */
	return error;
}

/*
 * Draws the coverage of a <mask> element for a box: a bitmap of width by height pixels, white, its alpha how much of the
 * box shows there.  place gives the area the bitmap covers around the box's border box, and the box's size; the mask's
 * content is drawn in CSS pixels from the border box's top left (the box's units for maskContentUnits
 * objectBoundingBox), styled by the page's styles, and cut to the mask's region.
 *
 * Returns 0, or an errno value (EINVAL for an area with no size).
 */
int
page_svg_mask(
	const struct dom_element *mask,
	struct img_bitmap *bitmap,
	const struct page_svg_mask_place *place,
	int width,
	int height,
	const struct page_svg_paint *paint,
	int *has_text)
{
	struct svg_canvas canvas;
	struct svg_run run;
	struct svg_style plain;
	struct svg_matrix matrix;
	struct svg_matrix content;
	struct svg_matrix unit;
	float box[4];
	float region[4];
	float saved_width;
	float saved_height;
	float across;
	float down;
	float alpha;
	uint32_t alpha_byte;
	size_t count;
	size_t index;
	int boxed;
	int has_ink;
	int error;

	/* An area or a box of no size has nothing to draw. */
	if (width < 1 || height < 1)
		return EINVAL;
	if (place->width <= 0.0f || place->height <= 0.0f || place->zoom <= 0.0f)
		return EINVAL;

	/* The canvas of the bitmap's size, drawn with the fonts and the document's web fonts. */
	memset(&run, 0, sizeof(run));
	run.text = paint->text;
	run.page = paint->page;
	run.font_scope = paint->font_scope;
	canvas.run = &run;
	canvas.width = width;
	canvas.height = height;
	canvas.top = height;
	canvas.bottom = 0;
	canvas.left = width;
	canvas.right = 0;
	canvas.sink = &svg_sink_cpu;
	canvas.record = NULL;
	canvas.frame = 0;
	canvas.pixels = calloc((size_t)width * (size_t)height * 4U, sizeof(float));
	canvas.coverage = calloc((size_t)width + 2U, sizeof(float));
	if (canvas.pixels == NULL || canvas.coverage == NULL) {
		free(canvas.pixels);
		free(canvas.coverage);
		return ENOMEM;
	}

	/* The content is styled by the page's engine, from the box's element and style. */
	if (paint->css != NULL && paint->style != NULL && place->owner != NULL) {
		run.css = paint->css;
		run.root = place->owner;
		run.root_style = paint->style;
		run.scratch = malloc(2U * sizeof(*run.scratch));
	}

	/* The user units are CSS pixels from the border box's top left, which the area puts in the bitmap. */
	across = (float)width / place->width;
	down = (float)height / place->height;
	matrix.a = place->zoom * across;
	matrix.b = 0.0f;
	matrix.c = 0.0f;
	matrix.d = place->zoom * down;
	matrix.e = -place->x * across;
	matrix.f = -place->y * down;

	/* The border box in user units, and the viewport percentages are of (the svg's that holds the mask). */
	box[0] = 0.0f;
	box[1] = 0.0f;
	box[2] = place->box_width / place->zoom;
	box[3] = place->box_height / place->zoom;
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	svg_view_width = box[2];
	svg_view_height = box[3];
	svg_clip_viewport(mask, &svg_view_width, &svg_view_height);

	/* The content drawn from initial values of its own, the mask being drawn (one that names itself inside is not). */
	memset(&plain, 0, sizeof(plain));
	plain.fill = 0xffffffffU;
	plain.fill_opacity = 1.0f;
	plain.opacity = 1.0f;
	plain.rule = SVG_NONZERO;
	plain.stroke_none = 1;
	plain.stroke_width = 1.0f;
	plain.stroke_opacity = 1.0f;
	run.clips[0] = mask;
	run.clip_count = 1;
	run.mask_count = 1;
	svg_content_start(&run, mask, &plain);

	/* The region the mask covers, its lengths of the mask's own font size, and the content in the box's units when it says so. */
	svg_mask_region_in(mask, "maskUnits", box, plain.font_size, region);
	content = matrix;
	boxed = svg_mask_boxed(mask, "maskContentUnits", 0);
	if (boxed) {
		unit.a = box[2];
		unit.b = 0.0f;
		unit.c = 0.0f;
		unit.d = box[3];
		unit.e = box[0];
		unit.f = box[1];
		svg_matrix_multiply(&content, &matrix, &unit);
	}
	error = svg_walk(&canvas, &mask->node, &content, &plain, 1);

	/* What was drawn becomes the coverage. */
	if (error == 0)
		svg_mask_cover(&run, mask, &matrix, region, place->mode, &canvas);
	if (error == 0)
		error = img_bitmap_create(bitmap, width, height);
	if (error == 0) {
		count = (size_t)width * (size_t)height;
		has_ink = 0;
		for (index = 0; index < count; index++) {
			alpha = canvas.pixels[index * 4U + 3U];
			if (alpha < 0.0f)
				alpha = 0.0f;
			if (alpha > 1.0f)
				alpha = 1.0f;
			alpha_byte = (uint32_t)(alpha * 255.0f + 0.5f);
			if (alpha_byte != 0U)
				has_ink = 1;
			bitmap->pixels[index] = (alpha_byte << 24) | 0x00ffffffU;
		}
		if (!has_ink)
			bitmap->blank = 1;
	}

	/* The viewport, the canvas, the tiles and the layers kept for the next one go. */
	svg_view_width = saved_width;
	svg_view_height = saved_height;
	free(run.scratch);
	run.scratch = NULL;
	svg_tiles_free(&run);
	while (run.spare_count > 0) {
		run.spare_count--;
		free(run.spare_pixels[run.spare_count]);
		free(run.spare_coverage[run.spare_count]);
	}
	free(canvas.pixels);
	free(canvas.coverage);

	/* The bitmap has the coverage, unless the drawing or the bitmap failed. */
	*has_text = run.has_text;
	return error;
}

/* Takes one more reference to a picture. */
void
page_svg_picture_retain(
	struct page_svg_picture *picture)
{
	picture->refs++;
}

/* Lets one reference to a picture go; the last frees it. */
void
page_svg_picture_release(
	struct page_svg_picture *picture)
{
	if (picture == NULL || --picture->refs != 0U)
		return;
	free((void *)picture->shapes);
	free((void *)picture->clips);
	free((void *)picture->parts);
	free(picture->points);
	free(picture->starts);
	free(picture);
}

/* Keeps the row of a coverage scan that is in a shape's extent. */
static void
svg_coverage_row(
	void *context,
	int row,
	int left,
	int right,
	const float *coverage)
{
	struct svg_coverage_context *keep;

	/* The columns outside the scan's are 0 in the line, which is made of zeros for this one shape. */
	(void)left;
	(void)right;
	keep = context;
	if (row < keep->top || row >= keep->top + keep->height)
		return;
	memcpy(&keep->cover[(size_t)(row - keep->top) * (size_t)keep->width], &coverage[keep->left], (size_t)keep->width * sizeof(float));
}

/*
 * Makes the coverage of a picture's shape: a bitmap of its extent whose
 * pixels are 0x00ffffff with the coverage (the scan page_svg_render fills
 * with) in the alpha.  A shape that is drawn through clips is refused
 * (EINVAL): the pictures made so far have none.
 *
 * Returns 0, EINVAL, or ENOMEM.
 */
int
page_svg_coverage(
	const struct page_svg_picture *picture,
	const struct page_svg_shape *shape,
	struct img_bitmap *mask)
{
	struct svg_coverage_context keep;
	struct svg_shape outline;
	float *line;
	size_t index;
	size_t pixel_count;
	uint32_t alpha;
	int error;

	if (shape->clip_count != 0)
		return EINVAL;
	keep.left = shape->left;
	keep.top = shape->top;
	keep.width = shape->right - shape->left;
	keep.height = shape->bottom - shape->top;
	pixel_count = (size_t)keep.width * (size_t)keep.height;
	keep.cover = calloc(pixel_count != 0U ? pixel_count : 1U, sizeof(float));
	line = calloc((size_t)picture->width + 2U, sizeof(float));
	outline.points = calloc(shape->outline.point_count != 0U ? shape->outline.point_count : 1U, sizeof(*outline.points));
	outline.count = shape->outline.point_count;
	outline.capacity = shape->outline.point_count;
	if (keep.cover == NULL || line == NULL || outline.points == NULL) {
		free(keep.cover);
		free(line);
		free(outline.points);
		return ENOMEM;
	}

	/* The same scan as the drawing's, over the shape's own points. */
	for (index = 0; index < shape->outline.point_count; index++) {
		outline.points[index].x = shape->outline.points[index * 2U];
		outline.points[index].y = shape->outline.points[index * 2U + 1U];
	}
	for (index = 0; index < shape->outline.subpath_count; index++)
		outline.points[shape->outline.starts[index]].begin = 1;
	error = svg_scan(picture->width, picture->height, line, &outline, shape->outline.evenodd ? SVG_EVENODD : SVG_NONZERO,
	    svg_coverage_row, &keep);
	free(line);
	free(outline.points);
	if (error == 0)
		error = img_bitmap_create(mask, keep.width, keep.height);
	if (error != 0) {
		free(keep.cover);
		return error;
	}
	for (index = 0; index < pixel_count; index++) {
		float cover;

		cover = keep.cover[index];
		if (cover > 1.0f)
			cover = 1.0f;
		alpha = (uint32_t)(cover * 255.0f + 0.5f);
		mask->pixels[index] = (alpha << 24) | 0x00ffffffU;
	}
	free(keep.cover);
	wb_stats_add(WB_STAT_SVG_MASK_PIXELS, (int64_t)pixel_count);
	return 0;
}

/* Counts one more element visited; 0 when the picture has visited its share. */
static int
svg_visit(struct svg_run *run)
{
	if (run->visits >= SVG_VISITS_MAX)
		return 0;
	run->visits++;
	return 1;
}

/* Counts count layers of the canvas's size; 0 when the picture has allocated its share. */
static int
svg_layers_allowed(
	const struct svg_canvas *canvas,
	int count)
{
	unsigned long cost;

	cost = (unsigned long)count * (unsigned long)canvas->width * (unsigned long)canvas->height;
	if (cost > SVG_LAYER_PIXELS_MAX || canvas->run->layer_pixels > SVG_LAYER_PIXELS_MAX - cost)
		return 0;
	canvas->run->layer_pixels += cost;
	return 1;
}

/*
 * Whether the target holds the use or a <use> being drawn, so that drawing
 * it would draw it again.  The ancestors are followed through the SVG
 * elements only; more of them than a drawing nests is taken as a cycle.
 */
static int
svg_use_circular(
	const struct svg_run *run,
	const struct dom_element *use,
	const struct dom_element *target)
{
	const struct dom_node *node;
	const struct dom_element *host;
	int index;
	int steps;

	for (index = -1; index < run->use_count; index++) {
		host = index < 0 ? use : run->uses[index];
		node = &host->node;
		steps = 0;
		while (node != NULL && node->type == DOM_ELEMENT &&
		    ((const struct dom_element *)node)->ns == DOM_NS_SVG) {
			if (node == &target->node)
				return 1;
			if (++steps > SVG_ANCESTORS_MAX)
				return 1;
			node = node->parent;
		}
	}
	return 0;
}

/*
 * Draws a clipPath element's geometry into canvas in the clipped element's
 * coordinate space, applying clipPath's own transform, clipPathUnits, and
 * any clip-path on the clipPath element itself.
 */
static int
svg_clip_content(
	struct svg_canvas *canvas,
	const struct dom_element *clip,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	int depth)
{
	struct svg_canvas inner_layer;
	struct svg_canvas outer_mask;
	struct svg_style plain;
	struct svg_matrix content;
	struct svg_matrix placed;
	struct svg_matrix unit;
	struct svg_matrix local;
	const struct dom_element *outer;
	const struct css_style *clip_computed;
	const struct css_style *clip_kept;
	struct css_style *clip_copy;
	float box[4];
	int boxed;
	int clip_boxed;
	int styled;
	int error;

	/* Deeply nested clip paths draw nothing. */
	if (canvas->run->clip_count >= SVG_CLIP_DEPTH)
		return 0;

	/* objectBoundingBox clips everything out when the target has no non-empty box; an unknown box leaves it unclipped. */
	clip_boxed = 0;
	if (svg_mask_boxed(clip, "clipPathUnits", 0)) {
		error = svg_reference_box(canvas->run, element, style, 0, box, &boxed);
		if (error != 0)
			return error;
		if (canvas->run->box_unknown)
			return 0;
		if (!boxed || box[2] <= 0.0f || box[3] <= 0.0f)
			return 0;
		clip_boxed = 1;
	}

	/* Initial style for the clipPath's content, with its computed style and transform. */
	memset(&plain, 0, sizeof(plain));
	plain.fill = 0xffffffffU;
	plain.fill_opacity = 1.0f;
	plain.opacity = 1.0f;
	plain.rule = SVG_NONZERO;
	plain.clip_rule = SVG_NONZERO;
	plain.stroke_none = 1;
	plain.stroke_width = 1.0f;
	plain.stroke_opacity = 1.0f;
	canvas->run->clips[canvas->run->clip_count++] = clip;
	styled = canvas->run->use_styled;
	canvas->run->use_styled = canvas->run->use_count;
	svg_content_start(canvas->run, clip, &plain);
	clip_copy = NULL;
	clip_kept = NULL;
	clip_computed = plain.css != NULL ? plain.css : svg_css_of(canvas->run, clip, NULL, &clip_copy, &clip_kept);
	placed = *matrix;
	if (svg_transform_of(clip, clip_computed, plain.font_size, &local))
		svg_matrix_multiply(&placed, &placed, &local);
	content = placed;
	if (clip_boxed) {
		unit.a = box[2];
		unit.b = 0.0f;
		unit.c = 0.0f;
		unit.d = box[3];
		unit.e = box[0];
		unit.f = box[1];
		svg_matrix_multiply(&content, &placed, &unit);
	}
	outer = svg_effect_of(canvas->run, clip, clip_computed, "clip-path", "clipPath");
	free(clip_copy);
	svg_style_clip(canvas->run, &plain);

	/* Draws the clipPath's children, intersecting with its own clip-path when present. */
	if (outer == NULL) {
		error = svg_walk(canvas, &clip->node, &content, &plain, depth + 1);
	} else if (!svg_layers_allowed(canvas, 2)) {
		error = 0;
	} else {
		error = canvas->sink->apart(&inner_layer, canvas);
		if (error == 0) {
			error = canvas->sink->apart(&outer_mask, canvas);
			if (error != 0)
				canvas->sink->drop(&inner_layer);
		}
		if (error == 0) {
			error = svg_walk(&inner_layer, &clip->node, &content, &plain, depth + 1);
			if (error == 0) {
				canvas->run->box_unknown = 0;
				error = svg_clip_content(&outer_mask, outer, element, &placed, style, depth + 1);
			}
			if (error == 0) {
				error = canvas->sink->join(canvas, &inner_layer,
				    canvas->run->box_unknown ? NULL : &outer_mask, 1.0f, 0);
				canvas->run->box_unknown = 0;
			}
			canvas->sink->drop(&inner_layer);
			canvas->sink->drop(&outer_mask);
		}
	}
	canvas->run->use_styled = styled;
	canvas->run->clip_count--;
	return error;
}

/* Resolves a CSS basic-shape length against an SVG user-space reference size. */
static float
svg_shape_css_length(
	const struct css_length *length,
	float reference,
	float zoom)
{
	/* The computed lengths are under the zoom; the reference is not. */
	return css_length_at(length, reference * zoom) / zoom;
}

/*
 * Builds an SVG clip outline from a CSS basic shape (circle, ellipse, inset, polygon, path, shape, or geometry box).
 * The run's box_unknown is set when the reference box or shape cannot be told: the caller then clips nothing.
 */
static int
svg_clip_shape_build(
	struct svg_run *run,
	const struct dom_element *element,
	const struct svg_style *style,
	const struct css_shape *spec,
	const struct svg_matrix *matrix,
	struct svg_shape *out,
	enum svg_rule *rule)
{
	struct svg_matrix placed;
	struct vec_path vec_path;
	struct vec_path_view view;
	struct vec_lines lines;
	const struct vec_contour *contour;
	float box[4];
	float left;
	float top;
	float right;
	float bottom;
	float ref_w;
	float ref_h;
	float cx;
	float cy;
	float rx;
	float ry;
	float x;
	float y;
	float w;
	float h;
	float corner_x[4];
	float corner_y[4];
	float scale;
	float sum;
	float zoom;
	size_t begin;
	size_t contour_index;
	size_t vertex;
	unsigned index;
	int with_stroke;
	int boxed;
	int error;

	*rule = SVG_NONZERO;
	run->box_unknown = 0;
	if (spec == NULL)
		return 0;

	/* Reference box: view-box is viewport; fill/content/padding-box is fill bbox; default/border/stroke-box is stroke bbox. */
	if (spec->box == CSS_SHAPE_VIEW_BOX) {
		box[0] = 0.0f;
		box[1] = 0.0f;
		box[2] = svg_view_width;
		box[3] = svg_view_height;
		boxed = box[2] > 0.0f && box[3] > 0.0f;
	} else {
		with_stroke = spec->box != CSS_SHAPE_FILL_BOX &&
		    spec->box != CSS_SHAPE_CONTENT_BOX &&
		    spec->box != CSS_SHAPE_PADDING_BOX;
		error = svg_reference_box(run, element, style, with_stroke, box, &boxed);
		if (error != 0)
			return error;
	}
	if (!boxed || run->box_unknown)
		return 0;

	left = box[0];
	top = box[1];
	ref_w = fmaxf(box[2], 0.0f);
	ref_h = fmaxf(box[3], 0.0f);
	right = left + ref_w;
	bottom = top + ref_h;
	zoom = style->geometry_zoom > 0.0f ? style->geometry_zoom : 1.0f;

	switch (spec->kind) {
	case CSS_SHAPE_CIRCLE:
	case CSS_SHAPE_ELLIPSE:
		cx = svg_shape_css_length(&spec->at[0], ref_w, zoom);
		cy = svg_shape_css_length(&spec->at[1], ref_h, zoom);
		cx = spec->at_end[0] ? right - cx : left + cx;
		cy = spec->at_end[1] ? bottom - cy : top + cy;
		if (spec->kind == CSS_SHAPE_CIRCLE) {
			if (spec->radius_keyword[0] == CSS_SHAPE_CLOSEST)
				rx = fminf(fminf(fabsf(cx - left), fabsf(right - cx)), fminf(fabsf(cy - top), fabsf(bottom - cy)));
			else if (spec->radius_keyword[0] == CSS_SHAPE_FARTHEST)
				rx = fmaxf(fmaxf(fabsf(cx - left), fabsf(right - cx)), fmaxf(fabsf(cy - top), fabsf(bottom - cy)));
			else
				rx = svg_shape_css_length(&spec->radius[0], sqrtf((ref_w * ref_w + ref_h * ref_h) / 2.0f), zoom);
			ry = rx;
		} else {
			if (spec->radius_keyword[0] == CSS_SHAPE_CLOSEST)
				rx = fminf(fabsf(cx - left), fabsf(right - cx));
			else if (spec->radius_keyword[0] == CSS_SHAPE_FARTHEST)
				rx = fmaxf(fabsf(cx - left), fabsf(right - cx));
			else
				rx = svg_shape_css_length(&spec->radius[0], ref_w, zoom);
			if (spec->radius_keyword[1] == CSS_SHAPE_CLOSEST)
				ry = fminf(fabsf(cy - top), fabsf(bottom - cy));
			else if (spec->radius_keyword[1] == CSS_SHAPE_FARTHEST)
				ry = fmaxf(fabsf(cy - top), fabsf(bottom - cy));
			else
				ry = svg_shape_css_length(&spec->radius[1], ref_h, zoom);
		}
		if (rx <= 0.0f || ry <= 0.0f)
			return 0;
		return svg_shape_ellipse(out, matrix, cx, cy, rx, ry);
	case CSS_SHAPE_INSET:
		x = left + svg_shape_css_length(&spec->inset[CSS_LEFT], ref_w, zoom);
		y = top + svg_shape_css_length(&spec->inset[CSS_TOP], ref_h, zoom);
		w = fmaxf(right - svg_shape_css_length(&spec->inset[CSS_RIGHT], ref_w, zoom) - x, 0.0f);
		h = fmaxf(bottom - svg_shape_css_length(&spec->inset[CSS_BOTTOM], ref_h, zoom) - y, 0.0f);
		if (w <= 0.0f || h <= 0.0f)
			return 0;
		if (!spec->rounded)
			return svg_shape_rect(out, matrix, x, y, w, h, 0.0f, 0.0f);
		for (index = 0; index < 4U; index++) {
			corner_x[index] = fmaxf(svg_shape_css_length(&spec->round[index][0], ref_w, zoom), 0.0f);
			corner_y[index] = fmaxf(svg_shape_css_length(&spec->round[index][1], ref_h, zoom), 0.0f);
			if (corner_x[index] == 0.0f || corner_y[index] == 0.0f) {
				corner_x[index] = 0.0f;
				corner_y[index] = 0.0f;
			}
		}
		scale = 1.0f;
		sum = corner_x[0] + corner_x[1];
		if (sum > w && sum > 0.0f)
			scale = fminf(scale, w / sum);
		sum = corner_x[3] + corner_x[2];
		if (sum > w && sum > 0.0f)
			scale = fminf(scale, w / sum);
		sum = corner_y[0] + corner_y[3];
		if (sum > h && sum > 0.0f)
			scale = fminf(scale, h / sum);
		sum = corner_y[1] + corner_y[2];
		if (sum > h && sum > 0.0f)
			scale = fminf(scale, h / sum);
		for (index = 0; index < 4U; index++) {
			corner_x[index] *= scale;
			corner_y[index] *= scale;
		}
		error = svg_shape_point(out, matrix, x + corner_x[0], y, SVG_POINT_BEGIN);
		if (error == 0)
			error = svg_shape_point(out, matrix, x + w - corner_x[1], y, 0);
		if (error == 0 && corner_x[1] > 0.0f && corner_y[1] > 0.0f)
			error = svg_shape_arc(out, matrix, x + w - corner_x[1], y, corner_x[1], corner_y[1], 0.0f, 0, 1, x + w, y + corner_y[1]);
		if (error == 0)
			error = svg_shape_point(out, matrix, x + w, y + h - corner_y[2], 0);
		if (error == 0 && corner_x[2] > 0.0f && corner_y[2] > 0.0f)
			error = svg_shape_arc(out, matrix, x + w, y + h - corner_y[2], corner_x[2], corner_y[2], 0.0f, 0, 1, x + w - corner_x[2], y + h);
		if (error == 0)
			error = svg_shape_point(out, matrix, x + corner_x[3], y + h, 0);
		if (error == 0 && corner_x[3] > 0.0f && corner_y[3] > 0.0f)
			error = svg_shape_arc(out, matrix, x + corner_x[3], y + h, corner_x[3], corner_y[3], 0.0f, 0, 1, x, y + h - corner_y[3]);
		if (error == 0)
			error = svg_shape_point(out, matrix, x, y + corner_y[0], 0);
		if (error == 0 && corner_x[0] > 0.0f && corner_y[0] > 0.0f)
			error = svg_shape_arc(out, matrix, x, y + corner_y[0], corner_x[0], corner_y[0], 0.0f, 0, 1, x + corner_x[0], y);
		if (error == 0 && out->count > 0U)
			out->points[out->count - 1U].closed = 1;
		return error;
	case CSS_SHAPE_BOX:
		if (ref_w <= 0.0f || ref_h <= 0.0f)
			return 0;
		return svg_shape_rect(out, matrix, left, top, ref_w, ref_h, 0.0f, 0.0f);
	case CSS_SHAPE_POLYGON:
		*rule = spec->evenodd ? SVG_EVENODD : SVG_NONZERO;

		/* A path() keeps its data beside the rectangle around it; its origin is the box's. */
		if (spec->path_data != NULL) {
			placed = *matrix;
			placed.e += matrix->a * left + matrix->c * top;
			placed.f += matrix->b * left + matrix->d * top;
			return svg_shape_path(out, &placed, spec->path_data);
		}
		error = 0;
		for (index = 0; index < spec->point_count && error == 0; index++) {
			x = left + svg_shape_css_length(&spec->points[index][0], ref_w, zoom);
			y = top + svg_shape_css_length(&spec->points[index][1], ref_h, zoom);
			error = svg_shape_point(out, matrix, x, y, index == 0U ? SVG_POINT_BEGIN : 0);
		}
		if (error == 0 && out->count >= 3U)
			out->points[out->count - 1U].closed = 1;
		return error;
	case CSS_SHAPE_PATH:
		*rule = spec->evenodd ? SVG_EVENODD : SVG_NONZERO;
		vec_path_init(&vec_path);
		vec_lines_init(&lines);
		error = layout_shape_path(spec, left * zoom, top * zoom, ref_w * zoom, ref_h * zoom, &vec_path);
		if (error == 0) {
			vec_path_view_of(&vec_path, &view);
			error = vec_flatten(&view, NULL, VEC_TOLERANCE_DEFAULT, &lines);
		}
		if (error == 0) {
			for (contour_index = 0; contour_index < lines.contour_count && error == 0; contour_index++) {
				contour = &lines.contours[contour_index];
				if (contour->count < 3U)
					continue;
				begin = out->count;
				for (vertex = 0; vertex < contour->count && error == 0; vertex++) {
					x = lines.vertices[contour->first + vertex].x / zoom;
					y = lines.vertices[contour->first + vertex].y / zoom;
					error = svg_shape_point(out, matrix, x, y, vertex == 0U ? SVG_POINT_BEGIN : 0);
				}
				if (error == 0 && out->count > begin)
					out->points[begin].closed = 1;
			}
		}
		vec_lines_release(&lines);
		vec_path_release(&vec_path);
		return error == ENOMEM ? ENOMEM : 0;
	default:
		run->box_unknown = 1;
		return 0;
	}
}

/* Draws an element under an effect, or a viewport's children unclipped in its inner space. */
static int
svg_draw_effect_target(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	int is_viewport,
	float inner_width,
	float inner_height,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	int depth)
{
	float saved_width;
	float saved_height;
	int error;

	/* Non-viewports draw normally. */
	if (!is_viewport)
		return svg_draw_node(canvas, element, matrix, style, depth);

	/* Switches the percentage viewport size only while walking the viewport's children. */
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	svg_view_width = inner_width;
	svg_view_height = inner_height;
	error = svg_walk(canvas, &element->node, matrix, style, depth + 1);
	svg_view_width = saved_width;
	svg_view_height = saved_height;

	/* Propagates any drawing failure. */
	if (error != 0)
		return error;

	/* Reports successful drawing. */
	return 0;
}

/* Draws an element clipped by a CSS basic shape (whole when the outline cannot be told). */
static int
svg_draw_shape_clipped(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	int is_viewport,
	float inner_width,
	float inner_height,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	const struct css_shape *clip_shape,
	const struct svg_filter_use *filter,
	float opacity,
	int depth)
{
	struct svg_canvas layer;
	struct svg_canvas mask;
	struct svg_shape shape;
	enum svg_rule rule;
	int allowed;
	int error;

	/* The outline: an element that has none that can be told is drawn whole. */
	memset(&shape, 0, sizeof(shape));
	error = svg_clip_shape_build(canvas->run, element, style, clip_shape, matrix, &shape, &rule);
	if (error == 0 && canvas->run->box_unknown) {
		free(shape.points);
		return svg_draw_filtered(canvas, element, NULL, is_viewport, inner_width, inner_height, matrix, style, filter, opacity, depth);
	}

	/* The two layers, within the picture's share. */
	allowed = error == 0 && svg_layers_allowed(canvas, 2);
	if (!allowed) {
		free(shape.points);
		return error;
	}
	error = canvas->sink->apart(&layer, canvas);
	if (error != 0) {
		free(shape.points);
		return error;
	}
	error = canvas->sink->apart(&mask, canvas);
	if (error != 0) {
		free(shape.points);
		canvas->sink->drop(&layer);
		return error;
	}

	/* What is drawn (filtered), and where it is kept. */
	error = svg_draw_filtered(&layer, element, NULL, is_viewport, inner_width, inner_height, matrix, style, filter, 1.0f, depth);
	if (error == 0 && shape.count > 0U)
		error = svg_fill(&mask, &shape, 0xffffffffU, 1.0f, rule);
	free(shape.points);
	if (error == 0)
		error = canvas->sink->join(canvas, &layer, &mask, opacity, 0);
	canvas->sink->drop(&layer);
	canvas->sink->drop(&mask);
	return error;
}

/*
 * Draws an element through a clip path or a mask: the element is drawn on a
 * canvas of its own (through inner, its clip path, when it has both), the clip
 * path's shapes (filled, nonzero) or the mask's content, in the element's user
 * space, make a mask on another, and the first goes onto the canvas where
 * the second covers, with the opacity.
 */
static int
svg_draw_clipped(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	int is_viewport,
	float inner_width,
	float inner_height,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	const struct dom_element *clip,
	const struct dom_element *inner,
	const struct css_shape *inner_shape,
	const struct svg_filter_use *filter,
	float opacity,
	int depth)
{
	struct svg_canvas layer;
	struct svg_canvas mask;
	struct svg_style plain;
	struct svg_matrix content;
	struct svg_matrix unit;
	float box[4];
	float region[4];
	const float *covered;
	int regional;
	int boxed;
	unsigned long cost;
	int allowed;
	int masks;
	int styled;
	int error;

	/* Clip paths and masks nested too deep draw nothing. */
	if (canvas->run->clip_count >= SVG_CLIP_DEPTH)
		return 0;

	/*
	 * A mask past the picture's share of layers (its own two and the two of the clip path under it) is left out: what it
	 * would cover is drawn whole, still clipped, rather than not at all.
	 */
	masks = svg_name_is(clip, "mask");
	if (!masks && svg_mask_boxed(clip, "clipPathUnits", 0)) {
		error = svg_reference_box(canvas->run, element, style, 0, box, &boxed);
		if (error != 0)
			return error;
		if (canvas->run->box_unknown)
			return svg_draw_filtered(canvas, element, NULL, is_viewport, inner_width, inner_height, matrix, style, filter, opacity, depth);
		if (!boxed || box[2] <= 0.0f || box[3] <= 0.0f)
			return 0;
	}
	if (masks) {
		cost = (inner != NULL || inner_shape != NULL ? 4UL : 2UL) * (unsigned long)canvas->width * (unsigned long)canvas->height;
		if (cost > SVG_LAYER_PIXELS_MAX ||
		    canvas->run->layer_pixels > SVG_LAYER_PIXELS_MAX - cost) {
			if (inner != NULL)
				return svg_draw_clipped(canvas, element, is_viewport, inner_width, inner_height, matrix, style, inner, NULL, NULL, filter, opacity, depth);
			if (inner_shape != NULL)
				return svg_draw_shape_clipped(canvas, element, is_viewport, inner_width, inner_height, matrix, style, inner_shape, filter, opacity, depth);
			return svg_draw_filtered(canvas, element, NULL, is_viewport, inner_width, inner_height, matrix, style, filter, opacity, depth);
		}
	}

	/* A clip path past the share draws nothing. */
	allowed = svg_layers_allowed(canvas, 2);
	if (!allowed)
		return 0;
	error = canvas->sink->apart(&layer, canvas);
	if (error != 0)
		return error;
	error = canvas->sink->apart(&mask, canvas);
	if (error != 0) {
		canvas->sink->drop(&layer);
		return error;
	}

	/* What is covered, under its own clip path first when there is a mask over it, its filter innermost. */
	if (inner != NULL)
		error = svg_draw_clipped(&layer, element, is_viewport, inner_width, inner_height, matrix, style, inner, NULL, NULL, filter, 1.0f, depth);
	else if (inner_shape != NULL)
		error = svg_draw_shape_clipped(&layer, element, is_viewport, inner_width, inner_height, matrix, style, inner_shape, filter, 1.0f, depth);
	else
		error = svg_draw_filtered(&layer, element, NULL, is_viewport, inner_width, inner_height, matrix, style, filter, 1.0f, depth);

	/* A mask's region and the matrix of its content, which can be in the units of the element's box. */
	covered = NULL;
	content = *matrix;
	if (error == 0 && masks) {
		error = svg_mask_region(canvas->run, clip, element, style, region, &regional);
		if (error == 0 && regional)
			covered = region;
		if (error == 0) {
			boxed = svg_mask_boxed(clip, "maskContentUnits", 0);
			if (boxed)
				error = svg_reference_box(canvas->run, element, style, 0, box, &boxed);
			if (error == 0 && boxed && !canvas->run->box_unknown) {
				unit.a = box[2];
				unit.b = 0.0f;
				unit.c = 0.0f;
				unit.d = box[3];
				unit.e = box[0];
				unit.f = box[1];
				svg_matrix_multiply(&content, matrix, &unit);
			}
		}
	}

	/* The clip path's or the mask's content, drawn from initial values of its own. */
	if (error == 0) {
		if (masks) {
			memset(&plain, 0, sizeof(plain));
			plain.fill = 0xffffffffU;
			plain.fill_opacity = 1.0f;
			plain.opacity = 1.0f;
			plain.rule = SVG_NONZERO;
			plain.clip_rule = SVG_NONZERO;
			plain.stroke_none = 1;
			plain.stroke_width = 1.0f;
			plain.stroke_opacity = 1.0f;
			canvas->run->clips[canvas->run->clip_count++] = clip;
			canvas->run->mask_count += masks;
			styled = canvas->run->use_styled;
			canvas->run->use_styled = canvas->run->use_count;
			svg_content_start(canvas->run, clip, &plain);
			error = svg_walk(&mask, &clip->node, &content, &plain, depth + 1);
			canvas->run->use_styled = styled;
			canvas->run->mask_count -= masks;
			canvas->run->clip_count--;
		} else {
			error = svg_clip_content(&mask, clip, element, matrix, style, depth);
		}
	}

	/* A mask's content becomes its coverage. */
	if (error == 0 && masks)
		svg_mask_cover(canvas->run, clip, matrix, covered, CSS_MASK_MATCH, &mask);
	if (error == 0)
		error = canvas->sink->join(canvas, &layer, &mask, opacity, 0);
	canvas->sink->drop(&layer);
	canvas->sink->drop(&mask);
	return error;
}

/* Gives a style (a clip path's plain one) the values a mask's or a pattern's content starts from: the initial ones, then the element's own. */
static void
svg_content_start(
	struct svg_run *run,
	const struct dom_element *holder,
	struct svg_style *style)
{
	const struct dom_element *chain[SVG_DEPTH];
	const struct css_style *computed;
	const struct dom_node *up;
	struct css_style *copy;
	int hidden;
	int count;

	/* The initial values that differ from a clip path's; whether the element itself is displayed does not matter. */
	style->fill = 0xff000000U;
	style->color = 0xff000000U;
	style->rule = SVG_NONZERO;
	style->clip_rule = SVG_NONZERO;
	style->stroke_miterlimit = 4.0f;
	style->font_size = 16.0f;
	style->font_weight = 400;
	style->geometry_zoom = 0.0f;
	hidden = 0;

	/* Without an engine, the attributes of the element's ancestors are inherited too, the outermost's read first. */
	count = 0;
	if (run->css == NULL) {
		for (up = holder->node.parent;
		    up != NULL && up->type == DOM_ELEMENT && count < SVG_DEPTH;
		    up = up->parent) {
			chain[count] = (const struct dom_element *)up;
			count++;
		}
	}
	while (count > 0) {
		count--;
		svg_style_read(chain[count], style, &hidden, 0);
	}
	svg_style_read(holder, style, &hidden, 0);

	/* The page's style of the element, worked out from the root's down. */
	copy = NULL;
	computed = svg_css_of(run, holder, NULL, &copy, &style->css);
	if (computed != NULL)
		svg_css_apply(style, holder->node.document, computed, &hidden);
	style->opacity = 1.0f;
	free(copy);
}

/* Tells whether a mask's units attribute of a name says objectBoundingBox; fallback when it has none that is valid. */
static int
svg_mask_boxed(
	const struct dom_element *mask,
	const char *name,
	int fallback)
{
	struct wb_buffer buffer;
	const char *text;
	int other;
	int boxed;

	/* The attribute's value, when it is one of the two. */
	boxed = fallback;
	wb_buffer_init(&buffer);
	text = svg_attribute(mask, name, &buffer);
	if (text != NULL) {
		other = strcmp(text, "objectBoundingBox");
		if (other == 0)
			boxed = 1;
		other = strcmp(text, "userSpaceOnUse");
		if (other == 0)
			boxed = 0;
	}
	wb_buffer_release(&buffer);

	/* Succeeded: the units. */
	return boxed;
}

/* Reads a mask's region attribute as a number or percentage of the bounding box; fallback when it has none that is valid. */
static float
svg_mask_fraction(
	const struct dom_element *mask,
	const char *name,
	float fallback)
{
	struct wb_buffer buffer;
	const char *text;
	float value;
	int valid;

	/* The attribute's number, when it has one. */
	valid = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(mask, name, &buffer);
	if (text != NULL)
		valid = svg_fraction(text, &value);
	wb_buffer_release(&buffer);
	if (!valid)
		value = fallback;

	/* Succeeded: the share. */
	return value;
}

/*
 * Finds the region (x, y, width, height, in the element's user space) outside which a mask covers nothing, from its x,
 * y, width and height (-10%, -10%, 120% and 120% by default).  Tells whether one applies: with the default units of
 * the bounding box, only to an element whose bounding box can be told (no text in it).
 */
static int
svg_mask_region(
	struct svg_run *run,
	const struct dom_element *mask,
	const struct dom_element *element,
	const struct svg_style *style,
	float region[4],
	int *regional)
{
	float box[4];
	int boxed;
	int found;
	int error;

	*regional = 0;

	/* In bounding box units, of the element's box. */
	memset(box, 0, sizeof(box));
	boxed = svg_mask_boxed(mask, "maskUnits", 1);
	if (boxed) {
		error = svg_reference_box(run, element, style, 0, box, &found);
		if (error != 0)
			return error;
		if (!found || run->box_unknown)
			return 0;
	}
	svg_mask_region_in(mask, "maskUnits", box, style->font_size, region);

	/* Succeeded: the region. */
	*regional = 1;
	return 0;
}

/*
 * The region of a mask (or a filter) over a box (x, y, width, height, in user units) with the default units of the
 * bounding box, or in user units (its units attribute userSpaceOnUse, percentages of the viewport then, and box not
 * read).
 */
static void
svg_mask_region_in(
	const struct dom_element *mask,
	const char *units,
	const float box[4],
	float font_size,
	float region[4])
{
	int boxed;

	/* In user units, percentages are of the viewport. */
	boxed = svg_mask_boxed(mask, units, 1);
	if (!boxed) {
		region[0] = svg_parse_attribute_number(mask, "x", font_size, -0.1f * svg_view_width);
		region[1] = svg_parse_attribute_number(mask, "y", font_size, -0.1f * svg_view_height);
		region[2] = svg_parse_attribute_number(mask, "width", font_size, 1.2f * svg_view_width);
		region[3] = svg_parse_attribute_number(mask, "height", font_size, 1.2f * svg_view_height);
		return;
	}

	/* In bounding box units. */
	region[0] = box[0] + svg_mask_fraction(mask, "x", -0.1f) * box[2];
	region[1] = box[1] + svg_mask_fraction(mask, "y", -0.1f) * box[3];
	region[2] = svg_mask_fraction(mask, "width", 1.2f) * box[2];
	region[3] = svg_mask_fraction(mask, "height", 1.2f) * box[3];
}

/*
 * Turns the content drawn for a mask into its coverage: the alpha takes the color's luminance, or keeps the alpha, as
 * mode says (enum css_mask_mode; CSS_MASK_MATCH: as the element's mask-type says, alpha keeping it), and nothing is
 * covered outside the region (NULL: no region), a rectangle of the user space matrix maps.
 */
static void
svg_mask_cover(
	struct svg_run *run,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const float *region,
	int mode,
	struct svg_canvas *mask)
{
	const struct css_style *computed;
	struct wb_buffer buffer;
	struct svg_matrix inverse;
	const char *text;
	float *pixel;
	float x;
	float y;
	float u;
	float v;
	int invertible;
	int other;
	int alpha;
	int row;
	int column;
	int error;

	/* A recording has no pixels. */
	if (mask->pixels == NULL)
		return;

	/* The mask-mode of the layer that names the element, else its computed mask-type (or without CSS, the style attribute or attribute). */
	alpha = 0;
	if (mode == CSS_MASK_ALPHA) {
		alpha = 1;
	} else if (mode == CSS_MASK_MATCH) {
		if (run != NULL && run->css != NULL && run->scratch != NULL) {
			error = svg_css_style(run, (struct dom_element *)element, run->scratch, &computed);
			if (error == 0 && computed != NULL && computed->mask_type == CSS_MASK_TYPE_ALPHA)
				alpha = 1;
		} else {
			wb_buffer_init(&buffer);
			text = svg_style_declaration(element, "mask-type", &buffer);
			if (text == NULL)
				text = svg_attribute(element, "mask-type", &buffer);
			if (text != NULL) {
				/* The value follows the colon, after any spaces. */
				while (*text == ' ')
					text++;
				other = strncmp(text, "alpha", 5);
				if (other == 0)
					alpha = 1;
			}
			wb_buffer_release(&buffer);
		}
	}

	/* A transform that flattens the picture drew nothing, so it needs no region. */
	if (region != NULL) {
		invertible = svg_matrix_invert(matrix, &inverse);
		if (!invertible)
			region = NULL;
	}

	/* Each pixel the content was drawn on. */
	for (row = mask->top; row < mask->bottom; row++) {
		for (column = mask->left; column < mask->right; column++) {
			pixel = &mask->pixels[((size_t)row * (size_t)mask->width + (size_t)column) * 4U];

			/* A pixel whose center is outside the region is not covered. */
			if (region != NULL) {
				x = (float)column + 0.5f;
				y = (float)row + 0.5f;
				u = inverse.a * x + inverse.c * y + inverse.e;
				v = inverse.b * x + inverse.d * y + inverse.f;
				if (u < region[0] || u >= region[0] + region[2] || v < region[1] || v >= region[1] + region[3]) {
					pixel[3] = 0.0f;
					continue;
				}
			}

			/* The luminance of the premultiplied color, so of the color times its alpha. */
			if (!alpha)
				pixel[3] = pixel[0] * 0.2125f + pixel[1] * 0.7154f + pixel[2] * 0.0721f;
		}
	}
}

/* Reads an element's href (xlink:href or href) as UTF-8 text in the buffer; NULL when it has none. */
static const char *
svg_href(
	const struct dom_element *element,
	struct wb_buffer *buffer)
{
	size_t index;

	for (index = 0; index < element->attribute_count; index++) {
		if (!svg_same_name(element->attributes[index].name, "href"))
			continue;
		if (vm_string_to_utf8(element->attributes[index].value, buffer) != 0)
			return NULL;
		return wb_buffer_string(buffer);
	}
	return NULL;
}

/* Reads an element's href (xlink:href or href) as UTF-8 text in the buffer, for the page; NULL when it has none. */
const char *
page_svg_href(
	const struct dom_element *element,
	struct wb_buffer *buffer)
{
	return svg_href(element, buffer);
}

/*
 * Finds the element a <use> names: a #id under the outermost element of its
 * own tree, or url#id in an SVG document of the page the url names
 * (page_svg_resource: one of the use's origin, come and parsed).  NULL for
 * none, one nested too deep, the use itself, or one not of the SVG namespace.
 */
static const struct dom_element *
svg_use_target(
	const struct svg_run *run,
	const struct dom_element *use,
	int depth)
{
	struct wb_buffer buffer;
	const struct dom_document *document;
	const struct dom_element *target;
	const struct dom_node *top;
	const char *text;
	const char *mark;

	wb_buffer_init(&buffer);
	text = svg_href(use, &buffer);
	if (text == NULL || depth > SVG_DEPTH) {
		wb_buffer_release(&buffer);
		return NULL;
	}
	target = NULL;
	mark = strchr(text, '#');
	if (mark == text) {
		/* An element of the use's own tree. */
		top = &use->node;
		while (top->parent != NULL && top->parent->type == DOM_ELEMENT)
			top = top->parent;
		target = svg_find_fragment(top, text + 1);
	} else if (mark != NULL && mark[1] != '\0' && run->page != NULL) {
		/* An element of another document, when the page has it. */
		document = page_svg_resource(run->page, use, text, (size_t)(mark - text));
		if (document != NULL)
			target = svg_find_fragment(&document->node, mark + 1);
	}
	wb_buffer_release(&buffer);
	if (target == NULL || target == use || target->ns != DOM_NS_SVG)
		return NULL;
	return target;
}

/* Tells whether element is a <g> whose SVG element children are all <use> or non-rendered definitions. */
static int
svg_group_only_uses(
	const struct dom_element *element)
{
	const struct dom_node *child;
	const struct dom_element *sub;

	if (!svg_name_is(element, "g"))
		return 0;
	for (child = element->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		sub = (const struct dom_element *)child;
		if (sub->ns != DOM_NS_SVG)
			continue;
		if (svg_name_is(sub, "use"))
			continue;
		if (svg_never_drawn(sub) && !svg_name_is(sub, "foreignObject"))
			continue;
		return 0;
	}
	return 1;
}

/* Draws a <use>: the element its href names (a #id of this svg, or of an SVG document the page has), under the use's style. */
static int
svg_draw_use(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	int depth)
{
	struct svg_matrix local;
	struct svg_matrix placed;
	struct svg_style own;
	const struct dom_element *target;
	const struct dom_element *target_clip;
	const struct dom_element *target_mask;
	const struct css_shape *target_shape;
	const struct css_style *computed;
	struct css_style *copy;
	struct svg_filter_use filter_store;
	const struct svg_filter_use *filter;
	float box[4];
	int boxed;
	int hidden;
	int clip_target;
	int error;

	/* The element the use names. */
	target = svg_use_target(canvas->run, element, depth);
	if (target == NULL)
		return 0;

	/* Inside a clipPath, a use element contributes only when it directly references a shape or text. */
	if (canvas->run->clip_count > canvas->run->mask_count) {
		clip_target = svg_clip_geometry_element(target);
		if (!clip_target)
			return 0;
	}

	/* Nested too deep, past the picture's share of elements, or holding itself, draws nothing. */
	if (canvas->run->use_count >= SVG_USE_DEPTH || !svg_visit(canvas->run))
		return 0;
	if (svg_use_circular(canvas->run, element, target))
		return 0;
	if (canvas->run->use_count + 1 >= SVG_USE_DEPTH && canvas->run->cover == NULL && svg_group_only_uses(target))
		return 0;

	/* The target's own style and transform, over the use's (matrix already carries the use's x and y). */
	own = *style;
	own.opacity = 1.0f;
	own.geometry_zoom = 0.0f;
	hidden = 0;
	svg_style_read(target, &own, &hidden, 0);
	canvas->run->uses[canvas->run->use_count] = element;
	canvas->run->targets[canvas->run->use_count] = target;
	canvas->run->use_count++;
	copy = NULL;
	computed = svg_css_of(canvas->run, target, style->css, &copy, &own.css);
	if (computed != NULL) {
		svg_css_apply(&own, target->node.document, computed, &hidden);
		own.opacity = computed->opacity;
	}
	svg_style_clip(canvas->run, &own);
	filter = svg_filter_of(canvas->run, target, computed, &filter_store);
	placed = *matrix;
	if (svg_transform_of(target, computed, own.font_size, &local))
		svg_matrix_multiply(&placed, matrix, &local);
	if (!hidden) {
		error = 0;
		target_clip = svg_effect_of(canvas->run, target, computed, "clip-path", "clipPath");
		target_mask = canvas->run->clip_count > canvas->run->mask_count ? NULL : svg_effect_of(canvas->run, target, computed, "mask", "mask");
		target_shape = (target_clip == NULL && computed != NULL && computed->clip_url == NULL) ? computed->clip_shape : NULL;

		/* Drops an objectBoundingBox mask when the referenced target has no known bounding box. */
		if (target_mask != NULL) {
			boxed = svg_mask_boxed(target_mask, "maskContentUnits", 0);
			if (boxed) {
				error = svg_reference_box(canvas->run, target, &own, 0, box, &boxed);
				if (error == 0 && (!boxed || canvas->run->box_unknown))
					target_mask = NULL;
			}
		}
		if (error == 0)
			error = svg_draw_faded(canvas, target, element, target_clip, target_shape, target_mask, &placed, &own, filter, style->opacity, depth + 1);
	} else {
		error = 0;
	}
	canvas->run->use_count--;
	free(copy);
	return error;
}

/* Draws an element, or the svg or symbol a use names as a viewport. */
static int
svg_draw_target(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct dom_element *use,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	int depth)
{
	if (use != NULL && (svg_name_is(element, "svg") || svg_name_is(element, "symbol")))
		return svg_draw_viewport(canvas, element, use, matrix, style, depth);
	return svg_draw_node(canvas, element, matrix, style, depth);
}

/* Whether what an element draws can overlap itself: a container's children, or a shape's fill and stroke. */
static int
svg_needs_layer(
	const struct dom_element *element,
	const struct svg_style *style)
{
	if (svg_name_is(element, "path") || svg_name_is(element, "rect") || svg_name_is(element, "circle") ||
	    svg_name_is(element, "ellipse") || svg_name_is(element, "polygon") || svg_name_is(element, "polyline"))
		return !style->fill_none && !style->stroke_none && style->stroke_width > 0.0f;
	return svg_name_is(element, "text") || svg_name_is(element, "g") || svg_name_is(element, "a") || svg_name_is(element, "switch") ||
	    svg_name_is(element, "svg") || svg_name_is(element, "symbol") || svg_name_is(element, "use") ||
	    svg_name_is(element, "foreignObject");
}

/* Tells whether the current hit point falls inside a clipPath (including its own clip-path).  Returns 0 or an error (ENOMEM). */
static int
svg_hit_in_clip(
	struct svg_canvas *canvas,
	const struct dom_element *clip,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	int depth,
	int *inside)
{
	struct svg_style plain;
	struct svg_matrix content;
	struct svg_matrix placed;
	struct svg_matrix unit;
	struct svg_matrix local;
	const struct dom_element *outer;
	const struct css_style *clip_computed;
	const struct css_style *clip_kept;
	struct css_style *clip_copy;
	const struct dom_element *saved_hit;
	float box[4];
	int boxed;
	int clip_boxed;
	int styled;
	int saved_covered;
	int hit_inside;
	int error;

	*inside = 0;
	if (canvas->run->clip_count >= SVG_CLIP_DEPTH)
		return 0;
	clip_boxed = 0;
	if (svg_mask_boxed(clip, "clipPathUnits", 0)) {
		error = svg_reference_box(canvas->run, element, style, 0, box, &boxed);
		if (error != 0)
			return error;
		if (canvas->run->box_unknown) {
			*inside = 1;
			return 0;
		}
		if (!boxed || box[2] <= 0.0f || box[3] <= 0.0f)
			return 0;
		clip_boxed = 1;
	}
	memset(&plain, 0, sizeof(plain));
	plain.fill = 0xffffffffU;
	plain.fill_opacity = 1.0f;
	plain.opacity = 1.0f;
	plain.rule = SVG_NONZERO;
	plain.clip_rule = SVG_NONZERO;
	plain.stroke_none = 1;
	plain.stroke_width = 1.0f;
	plain.stroke_opacity = 1.0f;
	canvas->run->clips[canvas->run->clip_count++] = clip;
	styled = canvas->run->use_styled;
	canvas->run->use_styled = canvas->run->use_count;
	svg_content_start(canvas->run, clip, &plain);
	clip_copy = NULL;
	clip_kept = NULL;
	clip_computed = plain.css != NULL ? plain.css : svg_css_of(canvas->run, clip, NULL, &clip_copy, &clip_kept);
	placed = *matrix;
	if (svg_transform_of(clip, clip_computed, plain.font_size, &local))
		svg_matrix_multiply(&placed, &placed, &local);
	content = placed;
	if (clip_boxed) {
		unit.a = box[2];
		unit.b = 0.0f;
		unit.c = 0.0f;
		unit.d = box[3];
		unit.e = box[0];
		unit.f = box[1];
		svg_matrix_multiply(&content, &placed, &unit);
	}
	outer = svg_effect_of(canvas->run, clip, clip_computed, "clip-path", "clipPath");
	free(clip_copy);
	svg_style_clip(canvas->run, &plain);

	saved_covered = canvas->run->hit_covered;
	saved_hit = canvas->run->hit;
	canvas->run->hit_covered = 0;
	error = svg_walk(canvas, &clip->node, &content, &plain, depth + 1);
	hit_inside = canvas->run->hit_covered;
	canvas->run->hit_covered = saved_covered;
	canvas->run->hit = saved_hit;
	if (error == 0 && hit_inside && outer != NULL)
		error = svg_hit_in_clip(canvas, outer, element, &placed, style, depth + 1, &hit_inside);
	canvas->run->use_styled = styled;
	canvas->run->clip_count--;
	if (error != 0)
		return error;
	*inside = hit_inside;
	return 0;
}

/*
 * Draws an element with its opacity (style's, its own) times the inherited
 * one: what it draws is put on the canvas together, on a layer of its own
 * composited with the opacity (a clip path's or a mask's layer takes it at no cost).
 * What cannot overlap itself, and everything past the layers a picture may
 * have, scales its paints' alpha instead.
 */
static int
svg_draw_faded(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct dom_element *use,
	const struct dom_element *clip,
	const struct css_shape *clip_shape,
	const struct dom_element *mask,
	const struct svg_matrix *matrix,
	struct svg_style *style,
	const struct svg_filter_use *filter,
	float inherited,
	int depth)
{
	struct svg_canvas layer;
	struct svg_shape hit_shape;
	struct svg_matrix moved;
	struct svg_matrix shift;
	struct svg_matrix local_inner;
	struct svg_matrix inner;
	enum svg_rule hit_rule;
	float rect[4];
	float inner_width;
	float inner_height;
	float opacity;
	float use_x;
	float use_y;
	int is_viewport;
	int inside;
	int covered;
	int error;

	/* A <use>'s x and y are an additional translation after its transform, so its own clip-path and mask resolve there. */
	if (svg_name_is(element, "use")) {
		use_x = svg_geometry_of(element, style, SVG_GEOMETRY_X, 0.0f);
		use_y = svg_geometry_of(element, style, SVG_GEOMETRY_Y, 0.0f);
		if (use_x != 0.0f || use_y != 0.0f) {
			shift.a = 1.0f;
			shift.b = 0.0f;
			shift.c = 0.0f;
			shift.d = 1.0f;
			shift.e = use_x;
			shift.f = use_y;
			svg_matrix_multiply(&moved, matrix, &shift);
			matrix = &moved;
		}
	}

	/*
	 * A nested <svg> or <use>-referenced <svg>/<symbol> with its own
	 * clip-path or mask resolves those effects in its inner viewport
	 * coordinates (keeping outer percentage dimensions for the effects)
	 * and draws its children without viewport overflow clipping.
	 */
	is_viewport = 0;
	inner_width = svg_view_width;
	inner_height = svg_view_height;
	if (clip != NULL || clip_shape != NULL || mask != NULL) {
		if (svg_name_is(element, "symbol"))
			is_viewport = use != NULL;
		else if (svg_name_is(element, "svg"))
			is_viewport = use != NULL || element != canvas->run->root;
	}
	if (is_viewport) {
		if (!svg_viewport_transform(element, use, style->font_size, rect, &local_inner, &inner_width, &inner_height))
			return 0;
		svg_matrix_multiply(&inner, matrix, &local_inner);
		matrix = &inner;
	}

	opacity = style->opacity * inherited;
	if (canvas->run->hit_mode) {
		if (clip != NULL) {
			inside = 0;
			error = svg_hit_in_clip(canvas, clip, element, matrix, style, depth, &inside);
			if (error != 0)
				return error;
			if (!inside)
				return 0;
		}
		if (clip_shape != NULL) {
			memset(&hit_shape, 0, sizeof(hit_shape));
			error = svg_clip_shape_build(canvas->run, element, style, clip_shape, matrix, &hit_shape, &hit_rule);
			if (error != 0) {
				free(hit_shape.points);
				return error;
			}
			covered = canvas->run->box_unknown || (hit_shape.count > 0U &&
			    svg_shape_covers(&hit_shape, canvas->run->hit_x, canvas->run->hit_y, hit_rule));
			free(hit_shape.points);
			if (!covered)
				return 0;
		}
		style->opacity = opacity;
		if (is_viewport)
			return svg_draw_effect_target(canvas, element, 1, inner_width, inner_height, matrix, style, depth);
		return svg_draw_target(canvas, element, use, matrix, style, depth);
	}
	if (opacity <= 0.0f)
		return 0;
	if (mask != NULL) {
		/* The filter, then the clip path, then the mask, then the opacity. */
		style->opacity = 1.0f;
		return svg_draw_clipped(canvas, element, is_viewport, inner_width, inner_height, matrix, style, mask, clip, clip_shape, filter, opacity, depth);
	}

	/* A clip path alone, then the opacity. */
	if (clip != NULL) {
		style->opacity = 1.0f;
		return svg_draw_clipped(canvas, element, is_viewport, inner_width, inner_height, matrix, style, clip, NULL, NULL, filter, opacity, depth);
	}

	/* A basic-shape clip-path, then the opacity. */
	if (clip_shape != NULL) {
		style->opacity = 1.0f;
		return svg_draw_shape_clipped(canvas, element, is_viewport, inner_width, inner_height, matrix, style, clip_shape, filter, opacity, depth);
	}

	/* A filter alone, then the opacity. */
	if (filter != NULL) {
		style->opacity = 1.0f;
		return svg_draw_filtered(canvas, element, use, is_viewport, inner_width, inner_height, matrix, style, filter, opacity, depth);
	}

	/* Fades take at most half the picture's budget of layers, which keeps the rest for clips. */
	if (opacity < 1.0f && canvas->run->fades < SVG_FADE_DEPTH && svg_needs_layer(element, style) &&
	    canvas->run->layer_pixels < SVG_LAYER_PIXELS_MAX / 2 &&
	    (unsigned long)canvas->width * (unsigned long)canvas->height <=
	    SVG_LAYER_PIXELS_MAX / 2 - canvas->run->layer_pixels &&
	    svg_layers_allowed(canvas, 1) && canvas->sink->apart(&layer, canvas) == 0) {
		style->opacity = 1.0f;
		canvas->run->fades++;
		error = svg_draw_target(&layer, element, use, matrix, style, depth);
		canvas->run->fades--;
		if (error == 0)
			error = canvas->sink->join(canvas, &layer, NULL, opacity, 0);
		canvas->sink->drop(&layer);
		return error;
	}
	style->opacity = opacity;
	return svg_draw_target(canvas, element, use, matrix, style, depth);
}

/*
 * The CPU sink's join: puts a layer onto a canvas (premultiplied "over"), scaled by the mask's alpha (none: 1) and the
 * opacity.  Only where both the layer and the mask were drawn on: elsewhere one of them is transparent.
 */
static int
svg_cpu_join(
	struct svg_canvas *canvas,
	const struct svg_canvas *layer,
	const struct svg_canvas *mask,
	float opacity,
	int blend)
{
	const float *source;
	float *pixel;
	size_t offset;
	float cover;
	float alpha;
	int channel;
	int left;
	int right;
	int top;
	int bottom;
	int row;
	int column;
	int error;

	/* The rows and columns both have. */
	left = layer->left;
	right = layer->right;
	top = layer->top;
	bottom = layer->bottom;
	if (mask != NULL) {
		if (mask->left > left)
			left = mask->left;
		if (mask->right < right)
			right = mask->right;
		if (mask->top > top)
			top = mask->top;
		if (mask->bottom < bottom)
			bottom = mask->bottom;
	}
	if (top >= bottom || left >= right)
		return 0;

	/* The canvas may be a layer nothing was drawn on yet. */
	error = svg_cpu_ready(canvas);
	if (error != 0)
		return error;
	if (top < canvas->top)
		canvas->top = top;
	if (bottom > canvas->bottom)
		canvas->bottom = bottom;
	if (left < canvas->left)
		canvas->left = left;
	if (right > canvas->right)
		canvas->right = right;

	for (row = top; row < bottom; row++) {
		offset = ((size_t)row * (size_t)canvas->width + (size_t)left) * 4U;
		for (column = left; column < right; column++, offset += 4U) {
			cover = mask != NULL ? mask->pixels[offset + 3U] : 1.0f;
			if (cover <= 0.0f)
				continue;
			if (cover > 1.0f)
				cover = 1.0f;
			cover *= opacity;
			source = &layer->pixels[offset];
			pixel = &canvas->pixels[offset];
			if (blend != 0) {
				svg_blend_pixel(pixel, source, cover, blend);
				continue;
			}
			alpha = source[3];
			for (channel = 0; channel < 4; channel++)
				pixel[channel] = source[channel] * cover + pixel[channel] * (1.0f - alpha * cover);
		}
	}
	return 0;
}

/*
 * Puts a premultiplied source pixel, times its cover, over a premultiplied
 * one by a blend mode (Compositing and Blending 1's general formula).
 */
static void
svg_blend_pixel(
	float *pixel,
	const float *source,
	float cover,
	int blend)
{
	float straight_source[3];
	float straight_under[3];
	float mixed[3];
	float over;
	float under;
	float sum;
	int channel;

	/* A source that covers nothing leaves the pixel. */
	over = source[3] * cover;
	under = pixel[3];
	if (!(over > 0.0f))
		return;

	/* plus-lighter adds the two, up to full. */
	if (blend == PAINT_BLEND_PLUS_LIGHTER) {
		for (channel = 0; channel < 4; channel++) {
			sum = source[channel] * cover + pixel[channel];
			if (sum > 1.0f)
				sum = 1.0f;
			pixel[channel] = sum;
		}
		return;
	}

	/* The colours unpremultiplied, and their mix. */
	for (channel = 0; channel < 3; channel++) {
		straight_source[channel] = source[channel] * cover / over;
		straight_under[channel] = 0.0f;
		if (under > 0.0f)
			straight_under[channel] = pixel[channel] / under;
	}
	paint_mix_color(blend, straight_under, straight_source, mixed);

	/* Each part by where the source and the backdrop cover: one alone, or both mixed. */
	for (channel = 0; channel < 3; channel++)
		pixel[channel] = (1.0f - under) * source[channel] * cover + (1.0f - over) * pixel[channel] + over * under * mixed[channel];
	pixel[3] = over + under * (1.0f - over);
}

/* Reads a viewBox: 1 for four numbers with a size, -1 for a width or a height of zero (nothing drawn), 0 for none (absent, or negative and so ignored). */
static int
svg_view_box_read(
	const struct dom_element *element,
	float box[4])
{
	struct wb_buffer buffer;
	const char *text;
	int count;
	int result;

	result = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(element, "viewBox", &buffer);
	if (text != NULL) {
		count = 0;
		while (count < 4 && svg_number(&text, &box[count]))
			count++;
		if (count == 4 && box[2] > 0.0f && box[3] > 0.0f)
			result = 1;
		else if (count == 4 && box[2] >= 0.0f && box[3] >= 0.0f)
			result = -1;
	}
	wb_buffer_release(&buffer);
	return result;
}

/* Reads preserveAspectRatio ([defer] <align> [meet|slice]); xMidYMid meet when it has none or is not valid. */
static void
svg_aspect_read(
	const struct dom_element *element,
	struct svg_aspect *aspect)
{
	static const char *names[] = { "Min", "Mid", "Max" };
	struct wb_buffer buffer;
	const char *text;
	int column;
	int row;
	int found;

	aspect->align_x = 0.5f;
	aspect->align_y = 0.5f;
	aspect->none = 0;
	aspect->slice = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(element, "preserveAspectRatio", &buffer);
	if (text == NULL) {
		wb_buffer_release(&buffer);
		return;
	}
	svg_skip(&text);
	if (strncmp(text, "defer", 5) == 0) {
		text += 5;
		svg_skip(&text);
	}
	found = 0;
	if (strncmp(text, "none", 4) == 0) {
		aspect->none = 1;
		text += 4;
		found = 1;
	} else if (strlen(text) >= 8 && text[0] == 'x' && text[4] == 'Y') {
		for (column = 0; column < 3 && !found; column++) {
			if (strncmp(text + 1, names[column], 3) != 0)
				continue;
			for (row = 0; row < 3 && !found; row++) {
				if (strncmp(text + 5, names[row], 3) != 0)
					continue;
				aspect->align_x = (float)column / 2.0f;
				aspect->align_y = (float)row / 2.0f;
				text += 8;
				found = 1;
			}
		}
	}
	if (found) {
		svg_skip(&text);
		if (strncmp(text, "slice", 5) == 0)
			aspect->slice = 1;
	}
	wb_buffer_release(&buffer);
}

/* The transform that fits a viewBox into a viewport of a width and a height at its origin. */
static void
svg_view_box_matrix(
	const float box[4],
	float width,
	float height,
	const struct svg_aspect *aspect,
	struct svg_matrix *matrix)
{
	float scale_x;
	float scale_y;

	scale_x = width / box[2];
	scale_y = height / box[3];
	if (!aspect->none) {
		if ((aspect->slice && scale_y > scale_x) || (!aspect->slice && scale_y < scale_x))
			scale_x = scale_y;
		scale_y = scale_x;
	}
	matrix->a = scale_x;
	matrix->b = 0.0f;
	matrix->c = 0.0f;
	matrix->d = scale_y;
	matrix->e = (width - box[2] * scale_x) * aspect->align_x - box[0] * scale_x;
	matrix->f = (height - box[3] * scale_y) * aspect->align_y - box[1] * scale_y;
}

/* Whether an element's overflow clips (hidden, the default, scroll or clip) rather than shows (visible, auto); the style attribute over the attribute. */
static int
svg_overflow_clips(
	const struct dom_element *element)
{
	struct wb_buffer buffer;
	const char *text;
	const char *value;
	int clips;

	value = NULL;
	clips = -1;
	wb_buffer_init(&buffer);
	text = svg_style_text(element, &buffer);
	while (text != NULL && (text = strstr(text, "overflow")) != NULL) {
		text += 8;
		while (*text == ' ')
			text++;
		if (*text != ':')
			continue;
		value = text + 1;
		while (*value == ' ')
			value++;
		clips = !(strncmp(value, "visible", 7) == 0 || strncmp(value, "auto", 4) == 0);
	}
	wb_buffer_release(&buffer);
	if (clips >= 0)
		return clips;
	clips = 1;
	wb_buffer_init(&buffer);
	text = svg_attribute(element, "overflow", &buffer);
	if (text != NULL) {
		svg_skip(&text);
		clips = !(strncmp(text, "visible", 7) == 0 || strncmp(text, "auto", 4) == 0);
	}
	wb_buffer_release(&buffer);
	return clips;
}

/* Computes the viewport rectangle, local child transform (x, y, and viewBox), and inner viewport size for a nested <svg> or <use>-referenced <svg>/<symbol>. */
static int
svg_viewport_transform(
	const struct dom_element *element,
	const struct dom_element *use,
	float font_size,
	float rect[4],
	struct svg_matrix *inner,
	float *view_width,
	float *view_height)
{
	struct svg_aspect aspect;
	struct svg_matrix place;
	struct svg_matrix fit;
	float box[4];
	float x;
	float y;
	float width;
	float height;
	int view;

	/* The position and the size in the parent's viewport; nothing for an empty one. */
	x = svg_parse_attribute_number(element, "x", font_size, 0.0f);
	y = svg_parse_attribute_number(element, "y", font_size, 0.0f);
	width = svg_parse_attribute_number(element, "width", font_size, svg_view_width);
	height = svg_parse_attribute_number(element, "height", font_size, svg_view_height);

	/* A <use> overrides the target <svg> or <symbol> width and height when specified. */
	if (use != NULL) {
		width = svg_parse_attribute_number(use, "width", font_size, width);
		height = svg_parse_attribute_number(use, "height", font_size, height);
	}

	/* Refuses an empty viewport or a zero-area viewBox. */
	if (!(width > 0.0f) || !(height > 0.0f))
		return 0;
	view = svg_view_box_read(element, box);
	if (view < 0)
		return 0;

	/* The children's transform: moved to x and y, then the viewBox fitted. */
	place.a = 1.0f;
	place.b = 0.0f;
	place.c = 0.0f;
	place.d = 1.0f;
	place.e = x;
	place.f = y;
	*inner = place;
	if (view > 0) {
		svg_aspect_read(element, &aspect);
		svg_view_box_matrix(box, width, height, &aspect, &fit);
		svg_matrix_multiply(inner, &place, &fit);
	}

	/* Reports the viewport rectangle and the inner percentage reference size. */
	rect[0] = x;
	rect[1] = y;
	rect[2] = width;
	rect[3] = height;
	*view_width = view > 0 ? box[2] : width;
	*view_height = view > 0 ? box[3] : height;
	return 1;
}

/*
 * Draws a nested <svg>, or the svg or symbol a <use> names, as a viewport of
 * its own: placed at its x and y with its width and height (the use's over
 * its own, 100% of the parent's viewport by default; a percentage is of the
 * parent's viewport), its viewBox fitted by preserveAspectRatio, its children
 * clipped to it unless overflow shows them, and their percentages of it.
 */
static int
svg_draw_viewport(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct dom_element *use,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	int depth)
{
	struct svg_matrix local_inner;
	struct svg_matrix inner;
	struct svg_canvas layer;
	struct svg_canvas mask;
	struct svg_shape shape;
	float rect[4];
	float x;
	float y;
	float width;
	float height;
	float next_width;
	float next_height;
	float saved_width;
	float saved_height;
	float left;
	float right;
	float top;
	float bottom;
	int clips;
	int error;

	/* The position, size, and inner transform in the parent's viewport; nothing for an empty one. */
	if (!svg_viewport_transform(element, use, style->font_size, rect, &local_inner, &next_width, &next_height))
		return 0;
	x = rect[0];
	y = rect[1];
	width = rect[2];
	height = rect[3];
	svg_matrix_multiply(&inner, matrix, &local_inner);

	/* Whether the clip matters: not for overflow shown, nor for a viewport (axis-aligned) that covers the canvas. */
	clips = svg_overflow_clips(element);
	if (clips && matrix->b == 0.0f && matrix->c == 0.0f) {
		left = matrix->a * x + matrix->e;
		right = matrix->a * (x + width) + matrix->e;
		top = matrix->d * y + matrix->f;
		bottom = matrix->d * (y + height) + matrix->f;
		if (left > right) {
			float swap = left;
			left = right;
			right = swap;
		}
		if (top > bottom) {
			float swap = top;
			top = bottom;
			bottom = swap;
		}
		if (left <= 0.0f && top <= 0.0f && right >= (float)canvas->width && bottom >= (float)canvas->height)
			clips = 0;
	}

	/* The children, their percentages of this viewport. */
	saved_width = svg_view_width;
	saved_height = svg_view_height;
	svg_view_width = next_width;
	svg_view_height = next_height;

	/* Past the picture's budget of layers the children are drawn unclipped, which keeps an icon that stays in its box. */
	if (clips && (canvas->run->hit_mode || !svg_layers_allowed(canvas, 2)))
		clips = 0;
	if (!clips) {
		error = svg_walk(canvas, &element->node, &inner, style, depth + 1);
	} else {
		/* The mask comes after the children so that nested viewports hold fewer canvases at once. */
		error = canvas->sink->apart(&layer, canvas);
		if (error == 0) {
			error = svg_walk(&layer, &element->node, &inner, style, depth + 1);
			if (error == 0)
				error = canvas->sink->apart(&mask, canvas);
			if (error == 0) {
				memset(&shape, 0, sizeof(shape));
				error = svg_shape_rect(&shape, matrix, x, y, width, height, 0.0f, 0.0f);
				if (error == 0)
					error = svg_fill(&mask, &shape, 0xffffffffU, 1.0f, SVG_NONZERO);
				free(shape.points);
				if (error == 0)
					error = canvas->sink->join(canvas, &layer, &mask, 1.0f, 0);
				canvas->sink->drop(&mask);
			}
			canvas->sink->drop(&layer);
		}
	}
	svg_view_width = saved_width;
	svg_view_height = saved_height;
	return error;
}

/* Placement roles for markers along a markable shape's vertices. */
enum svg_marker_role {
	SVG_MARKER_START,
	SVG_MARKER_MID,
	SVG_MARKER_END
};

/* One user-space segment of a markable shape with its start and end tangent angles. */
struct svg_marker_seg {
	float x0;
	float y0;
	float x1;
	float y1;
	float out_a;
	float in_a;
	int has_dir;
	int start;
	int closed;
};

/* One user-space vertex where a marker may be placed, with its auto-orient angle and role. */
struct svg_marker_vertex {
	float x;
	float y;
	float angle;
	enum svg_marker_role role;
};

static float svg_marker_bisect(float a_in, float a_out);
static int svg_marker_push_seg(struct svg_marker_seg **segs, size_t *count, size_t *cap, const struct svg_marker_seg *seg);
static int svg_marker_dir(float dx, float dy, float *angle);
static int svg_marker_arc_tangents(float x0, float y0, float rx, float ry, float rot, int large, int sweep, float x1, float y1, float *out_a, float *in_a);
static int svg_marker_line_read(const struct dom_element *element, float font_size, struct svg_marker_seg **segs, size_t *scount, size_t *scap);
static int svg_marker_points_read(const struct dom_element *element, struct svg_marker_seg **segs, size_t *scount, size_t *scap);
static int svg_marker_path_read(const struct dom_element *element, struct svg_marker_seg **segs, size_t *scount, size_t *scap);
static int svg_marker_emit_vertices(const struct svg_marker_seg *segs, size_t scount, struct svg_marker_vertex **out, size_t *count_out);
static int svg_marker_vertices(const struct dom_element *element, float font_size, struct svg_marker_vertex **out, size_t *count_out);
static float svg_marker_orient(const struct dom_element *marker, float auto_angle, enum svg_marker_role role);
static float svg_marker_ref(const struct dom_element *marker, const char *name, float origin, float extent, float font_size, int vertical);
static int svg_marker_fits_viewport(struct svg_run *run, const struct dom_element *marker, const struct svg_style *child_style, const struct svg_matrix *fit, float mw, float mh);
static int svg_draw_marker(struct svg_canvas *canvas, const struct dom_element *marker, const struct svg_matrix *matrix, const struct svg_style *style, float vx, float vy, float auto_angle, enum svg_marker_role role);

/* Tells whether an element is a markable shape that references at least one marker. */
static int
svg_has_markers(
	const struct dom_element *element,
	const struct svg_style *style)
{
	/* Requires at least one active marker reference. */
	if (style->marker_start[0] == '\0' &&
	    style->marker_mid[0] == '\0' &&
	    style->marker_end[0] == '\0')
		return 0;

	/* Only path, line, polyline and polygon are markable elements. */
	if (svg_name_is(element, "path"))
		return 1;
	if (svg_name_is(element, "line"))
		return 1;
	if (svg_name_is(element, "polyline"))
		return 1;
	if (svg_name_is(element, "polygon"))
		return 1;

	return 0;
}

/* Bisects an incoming and outgoing tangent angle in radians. */
static float
svg_marker_bisect(
	float a_in,
	float a_out)
{
	float cx;
	float sy;

	/* Sums the two unit tangent vectors; opposite vectors bisect to +90 degrees. */
	cx = cosf(a_in) + cosf(a_out);
	sy = sinf(a_in) + sinf(a_out);
	if (cx * cx + sy * sy < 1e-10f)
		return a_in + 1.5707963f;

	return atan2f(sy, cx);
}

/* Appends one segment to a growing marker-segment array up to SVG_POINTS_MAX. */
static int
svg_marker_push_seg(
	struct svg_marker_seg **segs,
	size_t *count,
	size_t *cap,
	const struct svg_marker_seg *seg)
{
	struct svg_marker_seg *grown;
	size_t next_cap;

	/* Stops appending once the per-shape point bound is reached. */
	if (*count >= SVG_POINTS_MAX)
		return 0;

	/* Grows the array exponentially when full. */
	if (*count == *cap) {
		next_cap = *cap == 0U ? 16U : *cap * 2U;
		grown = realloc(*segs, next_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*segs = grown;
		*cap = next_cap;
	}

	/* Stores the segment at the end of the array. */
	(*segs)[*count] = *seg;
	(*count)++;
	return 0;
}

/* Computes the direction angle of a non-zero displacement vector; 0 when zero-length. */
static int
svg_marker_dir(
	float dx,
	float dy,
	float *angle)
{
	/* Rejects zero-length displacements. */
	if (dx * dx + dy * dy <= 1e-12f)
		return 0;

	*angle = atan2f(dy, dx);
	return 1;
}

/* Computes exact start and end tangent angles for an SVG elliptical arc segment. */
static int
svg_marker_arc_tangents(
	float x0,
	float y0,
	float rx,
	float ry,
	float rot,
	int large,
	int sweep,
	float x1,
	float y1,
	float *out_a,
	float *in_a)
{
	double cp;
	double sp;
	double dx;
	double dy;
	double x1p;
	double y1p;
	double lam;
	double num;
	double den;
	double fac;
	double cxp;
	double cyp;
	double ux;
	double uy;
	double vx;
	double vy;
	double th;
	double dt;
	double sgn;
	double tx0;
	double ty0;
	double tx1;
	double ty1;

	/* Zero-length arcs have no direction; zero-radius arcs degenerate to straight lines. */
	rx = fabsf(rx);
	ry = fabsf(ry);
	if (x0 == x1 && y0 == y1)
		return 0;
	if (rx == 0.0f || ry == 0.0f) {
		*out_a = atan2f(y1 - y0, x1 - x0);
		*in_a = *out_a;
		return 1;
	}

	/* Converts endpoint parameterization to center parameterization. */
	cp = cos((double)rot * 3.14159265358979 / 180.0);
	sp = sin((double)rot * 3.14159265358979 / 180.0);
	dx = ((double)x0 - (double)x1) / 2.0;
	dy = ((double)y0 - (double)y1) / 2.0;
	x1p = cp * dx + sp * dy;
	y1p = -sp * dx + cp * dy;
	lam = (x1p * x1p) / ((double)rx * rx) + (y1p * y1p) / ((double)ry * ry);
	if (lam > 1.0) {
		rx = (float)((double)rx * sqrt(lam));
		ry = (float)((double)ry * sqrt(lam));
	}
	num = (double)rx * rx * ry * ry - (double)rx * rx * y1p * y1p - (double)ry * ry * x1p * x1p;
	den = (double)rx * rx * y1p * y1p + (double)ry * ry * x1p * x1p;
	fac = 0.0;
	if (den != 0.0 && num > 0.0)
		fac = sqrt(num / den);
	if (large == sweep)
		fac = -fac;
	cxp = fac * (double)rx * y1p / (double)ry;
	cyp = -fac * (double)ry * x1p / (double)rx;

	/* Computes the start angle, sweep delta and rotated endpoint derivatives. */
	ux = (x1p - cxp) / (double)rx;
	uy = (y1p - cyp) / (double)ry;
	vx = (-x1p - cxp) / (double)rx;
	vy = (-y1p - cyp) / (double)ry;
	th = atan2(uy, ux);
	dt = atan2(ux * vy - uy * vx, ux * vx + uy * vy);
	if (!sweep && dt > 0.0)
		dt -= 6.283185307179586;
	if (sweep && dt < 0.0)
		dt += 6.283185307179586;
	sgn = dt >= 0.0 ? 1.0 : -1.0;
	tx0 = -rx * sin(th) * sgn;
	ty0 = ry * cos(th) * sgn;
	tx1 = -rx * sin(th + dt) * sgn;
	ty1 = ry * cos(th + dt) * sgn;
	*out_a = (float)atan2(sp * tx0 + cp * ty0, cp * tx0 - sp * ty0);
	*in_a = (float)atan2(sp * tx1 + cp * ty1, cp * tx1 - sp * ty1);
	return 1;
}

/* Reads a <line> element into a single user-space marker segment. */
static int
svg_marker_line_read(
	const struct dom_element *element,
	float font_size,
	struct svg_marker_seg **segs,
	size_t *scount,
	size_t *scap)
{
	struct svg_marker_seg seg;

	/* Reads endpoints and computes the line's direction. */
	memset(&seg, 0, sizeof(seg));
	seg.x0 = svg_parse_attribute_number(element, "x1", font_size, 0.0f);
	seg.y0 = svg_parse_attribute_number(element, "y1", font_size, 0.0f);
	seg.x1 = svg_parse_attribute_number(element, "x2", font_size, 0.0f);
	seg.y1 = svg_parse_attribute_number(element, "y2", font_size, 0.0f);
	seg.has_dir = svg_marker_dir(seg.x1 - seg.x0, seg.y1 - seg.y0, &seg.out_a);
	seg.in_a = seg.out_a;
	seg.start = 1;
	return svg_marker_push_seg(segs, scount, scap, &seg);
}

/* Reads a <polyline> or <polygon> element's points attribute into marker segments. */
static int
svg_marker_points_read(
	const struct dom_element *element,
	struct svg_marker_seg **segs,
	size_t *scount,
	size_t *scap)
{
	struct svg_marker_seg seg;
	struct wb_buffer buffer;
	const char *text;
	const char *cursor;
	float px;
	float py;
	float sx;
	float sy;
	float lx;
	float ly;
	int first;
	int closed;
	int error;

	/* Walks coordinate pairs from the points attribute. */
	sx = 0.0f;
	sy = 0.0f;
	lx = 0.0f;
	ly = 0.0f;
	first = 1;
	closed = svg_name_is(element, "polygon");
	error = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(element, "points", &buffer);
	cursor = text;
	while (cursor != NULL && error == 0 && svg_number(&cursor, &px) && svg_number(&cursor, &py)) {
		if (first) {
			sx = px;
			sy = py;
			lx = px;
			ly = py;
			first = 0;
		} else {
			memset(&seg, 0, sizeof(seg));
			seg.x0 = lx;
			seg.y0 = ly;
			seg.x1 = px;
			seg.y1 = py;
			seg.start = *scount == 0U;
			seg.has_dir = svg_marker_dir(px - lx, py - ly, &seg.out_a);
			seg.in_a = seg.out_a;
			error = svg_marker_push_seg(segs, scount, scap, &seg);
			lx = px;
			ly = py;
		}
	}

	/* Appends the implicit closing segment for a polygon. */
	if (closed && !first && *scount > 0U && error == 0) {
		memset(&seg, 0, sizeof(seg));
		seg.x0 = lx;
		seg.y0 = ly;
		seg.x1 = sx;
		seg.y1 = sy;
		seg.closed = 1;
		seg.has_dir = svg_marker_dir(sx - lx, sy - ly, &seg.out_a);
		seg.in_a = seg.out_a;
		error = svg_marker_push_seg(segs, scount, scap, &seg);
	}
	wb_buffer_release(&buffer);
	return error;
}

/* Reads a <path> element's d attribute into marker segments. */
static int
svg_marker_path_read(
	const struct dom_element *element,
	struct svg_marker_seg **segs,
	size_t *scount,
	size_t *scap)
{
	struct svg_marker_seg seg;
	struct wb_buffer buffer;
	const char *text;
	const char *cursor;
	float v[6];
	float x;
	float y;
	float sx;
	float sy;
	float cx;
	float cy;
	float nx;
	float ny;
	float x1;
	float y1;
	float x2;
	float y2;
	char cmd;
	char prev;
	int new_sub;
	int rel;
	int ho;
	int hi;
	int large;
	int sweep;
	int error;

	/* Walks path commands, computing exact endpoint tangents for lines, Beziers and arcs. */
	x = 0.0f;
	y = 0.0f;
	sx = 0.0f;
	sy = 0.0f;
	cx = 0.0f;
	cy = 0.0f;
	cmd = 0;
	prev = 0;
	new_sub = 1;
	error = 0;
	wb_buffer_init(&buffer);
	text = svg_attribute(element, "d", &buffer);
	cursor = text;
	while (cursor != NULL && error == 0) {
		svg_skip(&cursor);
		if (*cursor == '\0')
			break;
		if ((*cursor >= 'A' && *cursor <= 'Z') || (*cursor >= 'a' && *cursor <= 'z')) {
			cmd = *cursor;
			cursor++;
		} else if (cmd == 0) {
			break;
		}
		if (cmd == 'Z' || cmd == 'z') {
			memset(&seg, 0, sizeof(seg));
			seg.x0 = x;
			seg.y0 = y;
			seg.x1 = sx;
			seg.y1 = sy;
			seg.start = new_sub;
			seg.closed = 1;
			seg.has_dir = svg_marker_dir(sx - x, sy - y, &seg.out_a);
			seg.in_a = seg.out_a;
			error = svg_marker_push_seg(segs, scount, scap, &seg);
			x = sx;
			y = sy;
			cx = x;
			cy = y;
			prev = cmd;
			new_sub = 1;
			cmd = 0;
			continue;
		}
		if (cmd == 'M' || cmd == 'm') {
			if (!svg_number(&cursor, &v[0]) || !svg_number(&cursor, &v[1]))
				break;
			x = cmd == 'm' ? x + v[0] : v[0];
			y = cmd == 'm' ? y + v[1] : v[1];
			sx = x;
			sy = y;
			cx = x;
			cy = y;
			new_sub = 1;
			prev = cmd;
			cmd = cmd == 'm' ? 'l' : 'L';
		} else if (cmd == 'L' || cmd == 'l' || cmd == 'H' || cmd == 'h' || cmd == 'V' || cmd == 'v') {
			nx = x;
			ny = y;
			if (cmd == 'L' || cmd == 'l') {
				if (!svg_number(&cursor, &v[0]) || !svg_number(&cursor, &v[1]))
					break;
				nx = cmd == 'l' ? x + v[0] : v[0];
				ny = cmd == 'l' ? y + v[1] : v[1];
			} else if (cmd == 'H' || cmd == 'h') {
				if (!svg_number(&cursor, &v[0]))
					break;
				nx = cmd == 'h' ? x + v[0] : v[0];
			} else {
				if (!svg_number(&cursor, &v[0]))
					break;
				ny = cmd == 'v' ? y + v[0] : v[0];
			}
			memset(&seg, 0, sizeof(seg));
			seg.x0 = x;
			seg.y0 = y;
			seg.x1 = nx;
			seg.y1 = ny;
			seg.start = new_sub;
			seg.has_dir = svg_marker_dir(nx - x, ny - y, &seg.out_a);
			seg.in_a = seg.out_a;
			error = svg_marker_push_seg(segs, scount, scap, &seg);
			x = nx;
			y = ny;
			cx = nx;
			cy = ny;
			new_sub = 0;
			prev = cmd;
		} else if (cmd == 'C' || cmd == 'c' || cmd == 'S' || cmd == 's') {
			rel = cmd == 'c' || cmd == 's';
			if (cmd == 'C' || cmd == 'c') {
				if (!svg_number(&cursor, &v[0]) || !svg_number(&cursor, &v[1]) ||
				    !svg_number(&cursor, &v[2]) || !svg_number(&cursor, &v[3]) ||
				    !svg_number(&cursor, &v[4]) || !svg_number(&cursor, &v[5]))
					break;
				x1 = rel ? x + v[0] : v[0];
				y1 = rel ? y + v[1] : v[1];
				x2 = rel ? x + v[2] : v[2];
				y2 = rel ? y + v[3] : v[3];
				nx = rel ? x + v[4] : v[4];
				ny = rel ? y + v[5] : v[5];
			} else {
				if (!svg_number(&cursor, &v[0]) || !svg_number(&cursor, &v[1]) ||
				    !svg_number(&cursor, &v[2]) || !svg_number(&cursor, &v[3]))
					break;
				x1 = (prev == 'C' || prev == 'c' || prev == 'S' || prev == 's') ? 2.0f * x - cx : x;
				y1 = (prev == 'C' || prev == 'c' || prev == 'S' || prev == 's') ? 2.0f * y - cy : y;
				x2 = rel ? x + v[0] : v[0];
				y2 = rel ? y + v[1] : v[1];
				nx = rel ? x + v[2] : v[2];
				ny = rel ? y + v[3] : v[3];
			}
			memset(&seg, 0, sizeof(seg));
			seg.x0 = x;
			seg.y0 = y;
			seg.x1 = nx;
			seg.y1 = ny;
			seg.start = new_sub;
			ho = svg_marker_dir(x1 - x, y1 - y, &seg.out_a);
			if (!ho)
				ho = svg_marker_dir(x2 - x, y2 - y, &seg.out_a);
			if (!ho)
				ho = svg_marker_dir(nx - x, ny - y, &seg.out_a);
			hi = svg_marker_dir(nx - x2, ny - y2, &seg.in_a);
			if (!hi)
				hi = svg_marker_dir(nx - x1, ny - y1, &seg.in_a);
			if (!hi)
				hi = svg_marker_dir(nx - x, ny - y, &seg.in_a);
			seg.has_dir = ho && hi;
			error = svg_marker_push_seg(segs, scount, scap, &seg);
			cx = x2;
			cy = y2;
			x = nx;
			y = ny;
			new_sub = 0;
			prev = cmd;
		} else if (cmd == 'Q' || cmd == 'q' || cmd == 'T' || cmd == 't') {
			rel = cmd == 'q' || cmd == 't';
			if (cmd == 'Q' || cmd == 'q') {
				if (!svg_number(&cursor, &v[0]) || !svg_number(&cursor, &v[1]) ||
				    !svg_number(&cursor, &v[2]) || !svg_number(&cursor, &v[3]))
					break;
				x1 = rel ? x + v[0] : v[0];
				y1 = rel ? y + v[1] : v[1];
				nx = rel ? x + v[2] : v[2];
				ny = rel ? y + v[3] : v[3];
			} else {
				if (!svg_number(&cursor, &v[0]) || !svg_number(&cursor, &v[1]))
					break;
				x1 = (prev == 'Q' || prev == 'q' || prev == 'T' || prev == 't') ? 2.0f * x - cx : x;
				y1 = (prev == 'Q' || prev == 'q' || prev == 'T' || prev == 't') ? 2.0f * y - cy : y;
				nx = rel ? x + v[0] : v[0];
				ny = rel ? y + v[1] : v[1];
			}
			memset(&seg, 0, sizeof(seg));
			seg.x0 = x;
			seg.y0 = y;
			seg.x1 = nx;
			seg.y1 = ny;
			seg.start = new_sub;
			ho = svg_marker_dir(x1 - x, y1 - y, &seg.out_a);
			if (!ho)
				ho = svg_marker_dir(nx - x, ny - y, &seg.out_a);
			hi = svg_marker_dir(nx - x1, ny - y1, &seg.in_a);
			if (!hi)
				hi = svg_marker_dir(nx - x, ny - y, &seg.in_a);
			seg.has_dir = ho && hi;
			error = svg_marker_push_seg(segs, scount, scap, &seg);
			cx = x1;
			cy = y1;
			x = nx;
			y = ny;
			new_sub = 0;
			prev = cmd;
		} else if (cmd == 'A' || cmd == 'a') {
			if (!svg_number(&cursor, &v[0]) || !svg_number(&cursor, &v[1]) ||
			    !svg_number(&cursor, &v[2]) || !svg_flag(&cursor, &large) ||
			    !svg_flag(&cursor, &sweep) || !svg_number(&cursor, &v[3]) ||
			    !svg_number(&cursor, &v[4]))
				break;
			nx = cmd == 'a' ? x + v[3] : v[3];
			ny = cmd == 'a' ? y + v[4] : v[4];
			memset(&seg, 0, sizeof(seg));
			seg.x0 = x;
			seg.y0 = y;
			seg.x1 = nx;
			seg.y1 = ny;
			seg.start = new_sub;
			seg.has_dir = svg_marker_arc_tangents(x, y, v[0], v[1], v[2], large, sweep, nx, ny, &seg.out_a, &seg.in_a);
			error = svg_marker_push_seg(segs, scount, scap, &seg);
			x = nx;
			y = ny;
			cx = nx;
			cy = ny;
			new_sub = 0;
			prev = cmd;
		} else {
			break;
		}
	}
	wb_buffer_release(&buffer);
	return error;
}

/* Emits marker vertices and auto-orient angles per subpath in linear time. */
static int
svg_marker_emit_vertices(
	const struct svg_marker_seg *segs,
	size_t scount,
	struct svg_marker_vertex **out,
	size_t *count_out)
{
	struct svg_marker_vertex *verts;
	int *has_in;
	size_t sub_start;
	size_t sub_end;
	size_t base;
	size_t vcount;
	size_t i;
	size_t j;
	size_t idx;
	size_t k;
	int closed;
	int has_prev;
	int has_next;
	int has_last_in;
	int has_first_out;
	int hi;
	int ho;
	float prev_a;
	float next_a;
	float last_in_a;
	float first_out_a;
	float ai;
	float ao;
	float ba;

	/* Allocates the worst-case vertex buffer (two per segment plus endpoints). */
	verts = malloc((scount * 2U + 2U) * sizeof(*verts));
	if (verts == NULL)
		return ENOMEM;

	/* Walks each subpath independently with one forward pass and one backward pass. */
	vcount = 0U;
	for (sub_start = 0U; sub_start < scount; ) {
		sub_end = sub_start + 1U;
		while (sub_end < scount && !segs[sub_end].start)
			sub_end++;
		base = vcount;
		closed = segs[sub_end - 1U].closed;
		has_in = calloc(sub_end - sub_start + 1U, sizeof(*has_in));
		if (has_in == NULL) {
			free(verts);
			return ENOMEM;
		}

		/* Forward pass: records coordinates, roles and nearest preceding non-zero incoming angle. */
		has_prev = 0;
		prev_a = 0.0f;
		for (i = sub_start; i <= sub_end; i++) {
			k = i - sub_start;
			if (i > sub_start && segs[i - 1U].has_dir) {
				has_prev = 1;
				prev_a = segs[i - 1U].in_a;
			}
			if (i < sub_end) {
				verts[base + k].x = segs[i].x0;
				verts[base + k].y = segs[i].y0;
			} else {
				verts[base + k].x = segs[sub_end - 1U].x1;
				verts[base + k].y = segs[sub_end - 1U].y1;
			}
			verts[base + k].angle = prev_a;
			has_in[k] = has_prev;
			if (i == 0U)
				verts[base + k].role = SVG_MARKER_START;
			else if (i == scount)
				verts[base + k].role = SVG_MARKER_END;
			else
				verts[base + k].role = SVG_MARKER_MID;
		}
		has_last_in = has_prev;
		last_in_a = prev_a;

		/* Backward pass: finds nearest following non-zero outgoing angle and bisects. */
		has_next = 0;
		next_a = 0.0f;
		for (j = sub_end + 1U; j > sub_start; j--) {
			idx = j - 1U;
			k = idx - sub_start;
			hi = has_in[k];
			ai = verts[base + k].angle;
			if (idx < sub_end && segs[idx].has_dir) {
				has_next = 1;
				next_a = segs[idx].out_a;
			}
			ho = has_next;
			ao = next_a;
			if (closed && idx == sub_end && !hi && has_last_in) {
				hi = 1;
				ai = last_in_a;
			}
			if (hi && ho)
				verts[base + k].angle = svg_marker_bisect(ai, ao);
			else if (ho)
				verts[base + k].angle = ao;
			else if (hi)
				verts[base + k].angle = ai;
			else
				verts[base + k].angle = 0.0f;
		}
		has_first_out = has_next;
		first_out_a = next_a;

		/* Applies the closing-vertex bisector to both start and end of a closed subpath. */
		if (closed) {
			if (has_last_in && has_first_out) {
				ba = svg_marker_bisect(last_in_a, first_out_a);
				verts[base].angle = ba;
				verts[base + (sub_end - sub_start)].angle = ba;
			} else if (has_first_out) {
				verts[base].angle = first_out_a;
				verts[base + (sub_end - sub_start)].angle = first_out_a;
			} else if (has_last_in) {
				verts[base].angle = last_in_a;
				verts[base + (sub_end - sub_start)].angle = last_in_a;
			}
		}
		free(has_in);
		vcount += (sub_end - sub_start) + 1U;
		sub_start = sub_end;
	}

	*out = verts;
	*count_out = vcount;
	return 0;
}

/* Extracts user-space marker vertices and auto-orient angles for a markable element. */
static int
svg_marker_vertices(
	const struct dom_element *element,
	float font_size,
	struct svg_marker_vertex **out,
	size_t *count_out)
{
	struct svg_marker_seg *segs;
	size_t scount;
	size_t scap;
	int error;

	/* Dispatches to the segment reader for the element's geometry kind. */
	*out = NULL;
	*count_out = 0U;
	segs = NULL;
	scount = 0U;
	scap = 0U;
	error = 0;
	if (svg_name_is(element, "line"))
		error = svg_marker_line_read(element, font_size, &segs, &scount, &scap);
	else if (svg_name_is(element, "polyline") || svg_name_is(element, "polygon"))
		error = svg_marker_points_read(element, &segs, &scount, &scap);
	else if (svg_name_is(element, "path"))
		error = svg_marker_path_read(element, &segs, &scount, &scap);
	if (error != 0 || scount == 0U) {
		free(segs);
		return error;
	}

	/* Emits the resolved vertex list and releases temporary segment storage. */
	error = svg_marker_emit_vertices(segs, scount, out, count_out);
	free(segs);
	return error;
}

/* Parses a marker's orient attribute (auto, auto-start-reverse, or angle in deg/rad/grad/turn). */
static float
svg_marker_orient(
	const struct dom_element *marker,
	float auto_angle,
	enum svg_marker_role role)
{
	struct wb_buffer buf;
	const char *text;
	const char *cursor;
	float num;
	float angle;

	/* Defaults to 0 radians when orient is absent or invalid. */
	angle = 0.0f;
	wb_buffer_init(&buf);
	text = svg_attribute(marker, "orient", &buf);
	if (text != NULL) {
		cursor = text;
		svg_skip(&cursor);
		if (strcmp(cursor, "auto") == 0) {
			angle = auto_angle;
		} else if (strcmp(cursor, "auto-start-reverse") == 0) {
			angle = auto_angle;
			if (role == SVG_MARKER_START)
				angle += 3.14159265f;
		} else if (svg_lone_number(&cursor, &num)) {
			if (*cursor == '\0' || strcmp(cursor, "deg") == 0)
				angle = num * 3.14159265f / 180.0f;
			else if (strcmp(cursor, "rad") == 0)
				angle = num;
			else if (strcmp(cursor, "grad") == 0)
				angle = num * 3.14159265f / 200.0f;
			else if (strcmp(cursor, "turn") == 0)
				angle = num * 6.2831853f;
		}
	}
	wb_buffer_release(&buf);
	return angle;
}

/* Parses refX or refY (keywords left/center/right/top/bottom or length/number in viewBox/viewport coordinates). */
static float
svg_marker_ref(
	const struct dom_element *marker,
	const char *name,
	float origin,
	float extent,
	float font_size,
	int vertical)
{
	struct wb_buffer buf;
	const char *text;
	const char *cursor;
	float val;
	float num;
	int valid;

	/* Defaults to 0 when the reference coordinate is absent or invalid. */
	val = 0.0f;
	valid = 0;
	wb_buffer_init(&buf);
	text = svg_attribute(marker, name, &buf);
	if (text != NULL) {
		cursor = text;
		svg_skip(&cursor);
		if ((!vertical && strcmp(cursor, "left") == 0) ||
		    (vertical && strcmp(cursor, "top") == 0)) {
			val = origin;
		} else if (strcmp(cursor, "center") == 0) {
			val = origin + extent * 0.5f;
		} else if ((!vertical && strcmp(cursor, "right") == 0) ||
		    (vertical && strcmp(cursor, "bottom") == 0)) {
			val = origin + extent;
		} else {
			num = svg_length(cursor, font_size, &valid);
			if (valid)
				val = num;
			else if (svg_lone_number(&cursor, &num) && *cursor == '%' && svg_at_end(cursor + 1))
				val = extent * num / 100.0f;
		}
	}
	wb_buffer_release(&buf);
	return val;
}

/* Tells whether a marker's content bounding box fits inside [0, mw] x [0, mh] so overflow clipping needs no layer. */
static int
svg_marker_fits_viewport(
	struct svg_run *run,
	const struct dom_element *marker,
	const struct svg_style *child_style,
	const struct svg_matrix *fit,
	float mw,
	float mh)
{
	const struct dom_node *child;
	const struct dom_element *el;
	struct svg_style sub_style;
	struct svg_matrix child_local;
	const struct css_style *computed;
	struct css_style *copy;
	float box[4];
	float x0;
	float y0;
	float x1;
	float y1;
	float eps;
	int hidden;
	int found;
	int fits;
	int error;

	/* Checks each rendered direct child against the marker viewport bounds. */
	eps = 1e-3f;
	copy = NULL;
	fits = 1;
	for (child = marker->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		el = (const struct dom_element *)child;
		if (el->ns != DOM_NS_SVG || svg_never_drawn(el))
			continue;
		/* Its style over the marker's: the lengths of its shape are its own, not the marker's. */
		sub_style = *child_style;
		sub_style.geometry_zoom = 0.0f;
		hidden = 0;
		svg_style_read(el, &sub_style, &hidden, 0);
		computed = svg_css_of(run, el, child_style->css, &copy, &sub_style.css);
		if (computed != NULL)
			svg_css_apply(&sub_style, el->node.document, computed, &hidden);
		if (hidden)
			continue;
		if (svg_has_markers(el, &sub_style) ||
		    svg_transform_of(el, computed, sub_style.font_size, &child_local)) {
			fits = 0;
			break;
		}
		found = 0;
		error = svg_reference_box(run, el, &sub_style, 1, box, &found);
		if (error != 0 || run->box_unknown) {
			fits = 0;
			break;
		}
		if (!found)
			continue;
		x0 = fit->a * box[0] + fit->e;
		y0 = fit->d * box[1] + fit->f;
		x1 = fit->a * (box[0] + box[2]) + fit->e;
		y1 = fit->d * (box[1] + box[3]) + fit->f;
		if (x0 < -eps || y0 < -eps || x1 > mw + eps || y1 > mh + eps) {
			fits = 0;
			break;
		}
	}

	/* The computed style of a child drawn for a <use> goes. */
	free(copy);
	return fits;
}

/* Renders a single <marker> at (vx, vy) with markerUnits, markerWidth/Height, refX/Y, viewBox, orient and overflow. */
static int
svg_draw_marker(
	struct svg_canvas *canvas,
	const struct dom_element *marker,
	const struct svg_matrix *matrix,
	const struct svg_style *style,
	float vx,
	float vy,
	float auto_angle,
	enum svg_marker_role role)
{
	struct svg_matrix vp;
	struct svg_matrix fit;
	struct svg_matrix local;
	struct svg_matrix dev_vp;
	struct svg_matrix dev_content;
	struct svg_style child_style;
	struct svg_aspect aspect;
	struct svg_canvas layer;
	struct svg_canvas mask;
	struct svg_shape clip_shape;
	struct wb_buffer buf;
	const char *units;
	float mw;
	float mh;
	float unit_scale;
	float vb[4];
	float rx;
	float ry;
	float rvx;
	float rvy;
	float angle;
	float ca;
	float sa;
	float saved_w;
	float saved_h;
	int have_vb;
	int clips;
	int k;
	int error;

	/* Guards against recursive marker references. */
	error = 0;
	if (canvas->run->marker_count >= SVG_MARKER_DEPTH)
		return 0;
	for (k = 0; k < canvas->run->marker_count; k++) {
		if (canvas->run->markers[k] == marker)
			return 0;
	}

	/* Resolves the marker's own inherited style and viewport dimensions. */
	memset(&child_style, 0, sizeof(child_style));
	svg_content_start(canvas->run, marker, &child_style);
	mw = svg_parse_attribute_number(marker, "markerWidth", child_style.font_size, 3.0f);
	mh = svg_parse_attribute_number(marker, "markerHeight", child_style.font_size, 3.0f);
	if (mw <= 0.0f || mh <= 0.0f)
		return 0;

	/* Resolves markerUnits scaling (strokeWidth by default, or userSpaceOnUse). */
	unit_scale = style->stroke_width;
	wb_buffer_init(&buf);
	units = svg_attribute(marker, "markerUnits", &buf);
	if (units != NULL && strcmp(units, "userSpaceOnUse") == 0)
		unit_scale = 1.0f;
	wb_buffer_release(&buf);
	if (unit_scale <= 0.0f)
		return 0;

	/* Computes the viewBox-to-viewport transform and reference point offset. */
	have_vb = svg_view_box_read(marker, vb);
	if (have_vb < 0)
		return 0;
	if (have_vb > 0) {
		svg_aspect_read(marker, &aspect);
		svg_view_box_matrix(vb, mw, mh, &aspect, &fit);
	} else {
		fit.a = 1.0f;
		fit.b = 0.0f;
		fit.c = 0.0f;
		fit.d = 1.0f;
		fit.e = 0.0f;
		fit.f = 0.0f;
	}
	rx = svg_marker_ref(marker, "refX", have_vb > 0 ? vb[0] : 0.0f, have_vb > 0 ? vb[2] : mw, child_style.font_size, 0);
	ry = svg_marker_ref(marker, "refY", have_vb > 0 ? vb[1] : 0.0f, have_vb > 0 ? vb[3] : mh, child_style.font_size, 1);
	rvx = fit.a * rx + fit.e;
	rvy = fit.d * ry + fit.f;

	/* Composes translation to vertex, orient rotation, unit scaling and reference offset. */
	angle = svg_marker_orient(marker, auto_angle, role);
	ca = cosf(angle) * unit_scale;
	sa = sinf(angle) * unit_scale;
	vp.a = ca;
	vp.b = sa;
	vp.c = -sa;
	vp.d = ca;
	vp.e = vx - (ca * rvx - sa * rvy);
	vp.f = vy - (sa * rvx + ca * rvy);
	svg_matrix_multiply(&local, &vp, &fit);
	svg_matrix_multiply(&dev_vp, matrix, &vp);
	svg_matrix_multiply(&dev_content, matrix, &local);

	/* Draws the marker's children, clipping to its viewport only when overflow requires it. */
	canvas->run->markers[canvas->run->marker_count] = marker;
	canvas->run->marker_count++;
	saved_w = svg_view_width;
	saved_h = svg_view_height;
	svg_view_width = have_vb > 0 ? vb[2] : mw;
	svg_view_height = have_vb > 0 ? vb[3] : mh;
	clips = svg_overflow_clips(marker) &&
	    !svg_marker_fits_viewport(canvas->run, marker, &child_style, &fit, mw, mh) &&
	    svg_layers_allowed(canvas, 2);
	if (!clips) {
		error = svg_walk(canvas, &marker->node, &dev_content, &child_style, 1);
	} else {
		error = canvas->sink->apart(&layer, canvas);
		if (error == 0) {
			error = svg_walk(&layer, &marker->node, &dev_content, &child_style, 1);
			if (error == 0)
				error = canvas->sink->apart(&mask, canvas);
			if (error == 0) {
				memset(&clip_shape, 0, sizeof(clip_shape));
				error = svg_shape_rect(&clip_shape, &dev_vp, 0.0f, 0.0f, mw, mh, 0.0f, 0.0f);
				if (error == 0)
					error = svg_fill(&mask, &clip_shape, 0xffffffffU, 1.0f, SVG_NONZERO);
				free(clip_shape.points);
				if (error == 0)
					error = canvas->sink->join(canvas, &layer, &mask, 1.0f, 0);
				canvas->sink->drop(&mask);
			}
			canvas->sink->drop(&layer);
		}
	}
	svg_view_width = saved_w;
	svg_view_height = saved_h;
	canvas->run->marker_count--;
	return error;
}

/* Paints marker-start, marker-mid and marker-end along a markable element's vertices. */
static int
svg_paint_markers(
	struct svg_canvas *canvas,
	const struct dom_element *element,
	const struct svg_matrix *matrix,
	const struct svg_style *style)
{
	struct svg_marker_vertex *verts;
	const struct dom_node *top;
	const struct dom_element *root;
	const struct dom_element *m_start;
	const struct dom_element *m_mid;
	const struct dom_element *m_end;
	const struct dom_element *marker;
	size_t count;
	size_t i;
	int error;

	/* Resolves the three marker references once against the document root. */
	top = &element->node;
	while (top->parent != NULL && top->parent->type == DOM_ELEMENT)
		top = top->parent;
	root = (const struct dom_element *)top;
	m_start = style->marker_start[0] != '\0' ? svg_find_id(&root->node, style->marker_start, 0) : NULL;
	if (m_start != NULL && !svg_name_is(m_start, "marker"))
		m_start = NULL;
	m_mid = style->marker_mid[0] != '\0' ? svg_find_id(&root->node, style->marker_mid, 0) : NULL;
	if (m_mid != NULL && !svg_name_is(m_mid, "marker"))
		m_mid = NULL;
	m_end = style->marker_end[0] != '\0' ? svg_find_id(&root->node, style->marker_end, 0) : NULL;
	if (m_end != NULL && !svg_name_is(m_end, "marker"))
		m_end = NULL;
	if (m_start == NULL && m_mid == NULL && m_end == NULL)
		return 0;

	/* Extracts vertices and renders each matching marker in document order. */
	verts = NULL;
	count = 0U;
	error = svg_marker_vertices(element, style->font_size, &verts, &count);
	if (error != 0 || count == 0U) {
		free(verts);
		return error;
	}
	for (i = 0U; i < count && error == 0; i++) {
		if (verts[i].role == SVG_MARKER_START)
			marker = m_start;
		else if (verts[i].role == SVG_MARKER_END)
			marker = m_end;
		else
			marker = m_mid;
		if (marker == NULL)
			continue;
		error = svg_draw_marker(canvas, marker, matrix, style, verts[i].x, verts[i].y, verts[i].angle, verts[i].role);
	}
	free(verts);
	return error;
}
