/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The content attributes of HTML elements (and Element) that a member only
 * reflects: one table of member, attribute and rule, from which each
 * interface's accessors are made when first read.
 *
 * A row names the member, the content attribute, how the two read and
 * write each other (the kinds below), and the interface.  The rows of one
 * interface stand together.  The DOMTokenList members (form.relList and
 * style.blocking) are in their interfaces' own tables, not here.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The rows of the table. */
#define REFLECT_ROW_COUNT	(sizeof(reflect_rows) / sizeof(reflect_rows[0]))

/* The room a name of an accessor function ("set ariaBrailleRoleDescription") takes. */
#define REFLECT_NAME_SIZE	64

/* The room the longest message of the loop member's IndexSizeError takes. */
#define REFLECT_MESSAGE_SIZE	160

/*
 * How a member and its content attribute read and write each other.
 */
enum reflect_kind {
	REFLECT_STR,		/* the attribute's text, "" when absent; setting writes String() */
	REFLECT_STRNULL,	/* REFLECT_STR, but setting null writes "" */
	REFLECT_NSTR,		/* null when absent; setting null or undefined removes the attribute */
	REFLECT_BOOL,		/* present or absent */
	REFLECT_URL,		/* the attribute resolved against the document's base */
	REFLECT_ENUM,		/* one of the keywords, else the row's default */
	REFLECT_ULONG,		/* a non-negative integer, the default when absent, invalid or too large */
	REFLECT_LONG,		/* a signed integer, the default when absent, invalid or out of range */
	REFLECT_CLAMP,		/* a non-negative integer held within the row's bounds */
	REFLECT_LOOP		/* -1 or a positive integer */
};

/*
 * One member: an instance stands for one accessor pair of an interface's
 * prototype.  Rows live as long as the program, and an accessor's functions
 * name their row by its place in the table.
 */
struct reflect_row {
	const char *member;
	const char *attribute;
	const char *const *keywords;	/* REFLECT_ENUM only; the first is what a missing attribute reads as */
	int32_t fallback;		/* the default of a number; for REFLECT_ENUM, the place of the keyword an unknown value reads as */
	int32_t low;			/* REFLECT_CLAMP only */
	int32_t high;			/* REFLECT_CLAMP only */
	uint8_t kind;			/* REFLECT_* */
	uint8_t interface;		/* BIND_* */
};

_Static_assert(BIND_INTERFACES <= 256, "an interface's number fits a byte of a reflected row");

/* The keywords of a text track's kind: a missing attribute reads as the first, an unknown value as the second. */
static const char *const track_kinds[] = { "subtitles", "metadata", "captions", "descriptions", "chapters", NULL };

/* The keywords of a table cell's scope: "" when missing or unknown. */
static const char *const cell_scopes[] = { "", "row", "col", "rowgroup", "colgroup", NULL };

/* The keywords of an image's fetch priority: auto when missing or unknown. */
static const char *const fetch_priorities[] = { "auto", "high", "low", NULL };

/*
 * The reflected members, the rows of one interface together and in the order
 * browsers list the interface's members.  The table is constant for the life
 * of the program; an accessor's functions name their row by its place in it,
 * and the number of an accessor made later is BIND_LAZY_REFLECT plus that
 * place.
 */
static const struct reflect_row reflect_rows[] = {
	{ "width", "width", NULL, 0, 0, 0, REFLECT_ULONG, BIND_HTML_VIDEO_ELEMENT },
	{ "height", "height", NULL, 0, 0, 0, REFLECT_ULONG, BIND_HTML_VIDEO_ELEMENT },
	{ "compact", "compact", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_ULIST_ELEMENT },
	{ "type", "type", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_ULIST_ELEMENT },
	{ "kind", "kind", track_kinds, 1, 0, 0, REFLECT_ENUM, BIND_HTML_TRACK_ELEMENT },
	{ "src", "src", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_TRACK_ELEMENT },
	{ "srclang", "srclang", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TRACK_ELEMENT },
	{ "label", "label", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TRACK_ELEMENT },
	{ "default", "default", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_TRACK_ELEMENT },
	{ "dateTime", "datetime", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TIME_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_SECTION_ELEMENT },
	{ "ch", "char", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_SECTION_ELEMENT },
	{ "chOff", "charoff", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_SECTION_ELEMENT },
	{ "vAlign", "valign", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_SECTION_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ROW_ELEMENT },
	{ "ch", "char", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ROW_ELEMENT },
	{ "chOff", "charoff", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ROW_ELEMENT },
	{ "vAlign", "valign", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ROW_ELEMENT },
	{ "bgColor", "bgcolor", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_TABLE_ROW_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ELEMENT },
	{ "border", "border", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ELEMENT },
	{ "frame", "frame", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ELEMENT },
	{ "rules", "rules", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ELEMENT },
	{ "summary", "summary", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ELEMENT },
	{ "width", "width", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_ELEMENT },
	{ "bgColor", "bgcolor", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_TABLE_ELEMENT },
	{ "cellPadding", "cellpadding", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_TABLE_ELEMENT },
	{ "cellSpacing", "cellspacing", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_TABLE_ELEMENT },
	{ "span", "span", NULL, 1, 1, 1000, REFLECT_CLAMP, BIND_HTML_TABLE_COL_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_COL_ELEMENT },
	{ "ch", "char", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_COL_ELEMENT },
	{ "chOff", "charoff", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_COL_ELEMENT },
	{ "vAlign", "valign", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_COL_ELEMENT },
	{ "width", "width", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_COL_ELEMENT },
	{ "colSpan", "colspan", NULL, 1, 1, 1000, REFLECT_CLAMP, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "rowSpan", "rowspan", NULL, 1, 0, 65534, REFLECT_CLAMP, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "headers", "headers", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "axis", "axis", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "height", "height", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "width", "width", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "ch", "char", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "chOff", "charoff", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "noWrap", "nowrap", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "vAlign", "valign", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "bgColor", "bgcolor", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "abbr", "abbr", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "scope", "scope", cell_scopes, 0, 0, 0, REFLECT_ENUM, BIND_HTML_TABLE_CELL_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_TABLE_CAPTION_ELEMENT },
	{ "cite", "cite", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_QUOTE_ELEMENT },
	{ "width", "width", NULL, 0, 0, 0, REFLECT_LONG, BIND_HTML_PRE_ELEMENT },
	{ "value", "value", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_PARAM_ELEMENT },
	{ "type", "type", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_PARAM_ELEMENT },
	{ "valueType", "valuetype", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_PARAM_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_PARAGRAPH_ELEMENT },
	{ "reversed", "reversed", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_OLIST_ELEMENT },
	{ "start", "start", NULL, 1, 0, 0, REFLECT_LONG, BIND_HTML_OLIST_ELEMENT },
	{ "type", "type", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_OLIST_ELEMENT },
	{ "compact", "compact", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_OLIST_ELEMENT },
	{ "cite", "cite", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_MOD_ELEMENT },
	{ "dateTime", "datetime", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_MOD_ELEMENT },
	{ "compact", "compact", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_MENU_ELEMENT },
	{ "behavior", "behavior", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_MARQUEE_ELEMENT },
	{ "bgColor", "bgcolor", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_MARQUEE_ELEMENT },
	{ "direction", "direction", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_MARQUEE_ELEMENT },
	{ "height", "height", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_MARQUEE_ELEMENT },
	{ "hspace", "hspace", NULL, 0, 0, 0, REFLECT_ULONG, BIND_HTML_MARQUEE_ELEMENT },
	{ "loop", "loop", NULL, -1, 0, 0, REFLECT_LOOP, BIND_HTML_MARQUEE_ELEMENT },
	{ "scrollAmount", "scrollamount", NULL, 6, 0, 0, REFLECT_ULONG, BIND_HTML_MARQUEE_ELEMENT },
	{ "scrollDelay", "scrolldelay", NULL, 85, 0, 0, REFLECT_ULONG, BIND_HTML_MARQUEE_ELEMENT },
	{ "trueSpeed", "truespeed", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_MARQUEE_ELEMENT },
	{ "vspace", "vspace", NULL, 0, 0, 0, REFLECT_ULONG, BIND_HTML_MARQUEE_ELEMENT },
	{ "width", "width", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_MARQUEE_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_LEGEND_ELEMENT },
	{ "value", "value", NULL, 0, 0, 0, REFLECT_LONG, BIND_HTML_LI_ELEMENT },
	{ "type", "type", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_LI_ELEMENT },
	{ "accept", "accept", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_INPUT_ELEMENT },
	{ "alt", "alt", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_INPUT_ELEMENT },
	{ "defaultChecked", "checked", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_INPUT_ELEMENT },
	{ "dirName", "dirname", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_INPUT_ELEMENT },
	{ "placeholder", "placeholder", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_INPUT_ELEMENT },
	{ "src", "src", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_INPUT_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_INPUT_ELEMENT },
	{ "useMap", "usemap", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_INPUT_ELEMENT },
	{ "useMap", "usemap", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_IMAGE_ELEMENT },
	{ "isMap", "ismap", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_IMAGE_ELEMENT },
	{ "fetchPriority", "fetchpriority", fetch_priorities, 0, 0, 0, REFLECT_ENUM, BIND_HTML_IMAGE_ELEMENT },
	{ "lowsrc", "lowsrc", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_IMAGE_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_IMAGE_ELEMENT },
	{ "hspace", "hspace", NULL, 0, 0, 0, REFLECT_ULONG, BIND_HTML_IMAGE_ELEMENT },
	{ "vspace", "vspace", NULL, 0, 0, 0, REFLECT_ULONG, BIND_HTML_IMAGE_ELEMENT },
	{ "longDesc", "longdesc", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_IMAGE_ELEMENT },
	{ "border", "border", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_IMAGE_ELEMENT },
	{ "version", "version", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_HTML_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_HEADING_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_HR_ELEMENT },
	{ "color", "color", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_HR_ELEMENT },
	{ "noShade", "noshade", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_HR_ELEMENT },
	{ "size", "size", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_HR_ELEMENT },
	{ "width", "width", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_HR_ELEMENT },
	{ "cols", "cols", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_FRAME_SET_ELEMENT },
	{ "rows", "rows", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_FRAME_SET_ELEMENT },
	{ "scrolling", "scrolling", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_FRAME_ELEMENT },
	{ "src", "src", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_FRAME_ELEMENT },
	{ "frameBorder", "frameborder", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_FRAME_ELEMENT },
	{ "longDesc", "longdesc", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_FRAME_ELEMENT },
	{ "noResize", "noresize", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_FRAME_ELEMENT },
	{ "marginHeight", "marginheight", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_FRAME_ELEMENT },
	{ "marginWidth", "marginwidth", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_FRAME_ELEMENT },
	{ "rel", "rel", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_FORM_ELEMENT },
	{ "color", "color", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_FONT_ELEMENT },
	{ "face", "face", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_FONT_ELEMENT },
	{ "size", "size", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_FONT_ELEMENT },
	{ "src", "src", NULL, 0, 0, 0, REFLECT_URL, BIND_HTML_EMBED_ELEMENT },
	{ "type", "type", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_EMBED_ELEMENT },
	{ "width", "width", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_EMBED_ELEMENT },
	{ "height", "height", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_EMBED_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_EMBED_ELEMENT },
	{ "align", "align", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_DIV_ELEMENT },
	{ "compact", "compact", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_DIRECTORY_ELEMENT },
	{ "value", "value", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_DATA_ELEMENT },
	{ "compact", "compact", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_DLIST_ELEMENT },
	{ "text", "text", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_BODY_ELEMENT },
	{ "link", "link", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_BODY_ELEMENT },
	{ "vLink", "vlink", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_BODY_ELEMENT },
	{ "aLink", "alink", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_BODY_ELEMENT },
	{ "bgColor", "bgcolor", NULL, 0, 0, 0, REFLECT_STRNULL, BIND_HTML_BODY_ELEMENT },
	{ "background", "background", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_BODY_ELEMENT },
	{ "clear", "clear", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_BR_ELEMENT },
	{ "noHref", "nohref", NULL, 0, 0, 0, REFLECT_BOOL, BIND_HTML_AREA_ELEMENT },
	{ "coords", "coords", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_ANCHOR_ELEMENT },
	{ "charset", "charset", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_ANCHOR_ELEMENT },
	{ "rev", "rev", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_ANCHOR_ELEMENT },
	{ "shape", "shape", NULL, 0, 0, 0, REFLECT_STR, BIND_HTML_ANCHOR_ELEMENT },
	{ "role", "role", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaAtomic", "aria-atomic", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaAutoComplete", "aria-autocomplete", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaBusy", "aria-busy", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaBrailleLabel", "aria-braillelabel", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaBrailleRoleDescription", "aria-brailleroledescription", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaChecked", "aria-checked", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaColCount", "aria-colcount", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaColIndex", "aria-colindex", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaColSpan", "aria-colspan", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaCurrent", "aria-current", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaDescription", "aria-description", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaDisabled", "aria-disabled", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaExpanded", "aria-expanded", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaHasPopup", "aria-haspopup", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaHidden", "aria-hidden", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaInvalid", "aria-invalid", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaKeyShortcuts", "aria-keyshortcuts", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaLabel", "aria-label", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaLevel", "aria-level", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaLive", "aria-live", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaModal", "aria-modal", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaMultiLine", "aria-multiline", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaMultiSelectable", "aria-multiselectable", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaOrientation", "aria-orientation", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaPlaceholder", "aria-placeholder", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaPosInSet", "aria-posinset", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaPressed", "aria-pressed", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaReadOnly", "aria-readonly", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaRelevant", "aria-relevant", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaRequired", "aria-required", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaRoleDescription", "aria-roledescription", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaRowCount", "aria-rowcount", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaRowIndex", "aria-rowindex", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaRowSpan", "aria-rowspan", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaSelected", "aria-selected", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaSetSize", "aria-setsize", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaSort", "aria-sort", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaValueMax", "aria-valuemax", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaValueMin", "aria-valuemin", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaValueNow", "aria-valuenow", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaValueText", "aria-valuetext", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaColIndexText", "aria-colindextext", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
	{ "ariaRowIndexText", "aria-rowindextext", NULL, 0, 0, 0, REFLECT_NSTR, BIND_ELEMENT },
};

static int reflect_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int reflect_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int reflect_key(struct vm_heap *heap, void *context, uint32_t index, vm_value *key);
static const struct reflect_row *reflect_callee_row(struct vm_realm *realm);
static int reflect_this(struct vm_realm *realm, const struct reflect_row *row, vm_value receiver, struct dom_element **element);
static int reflect_text_get(const struct reflect_row *row, const struct dom_element *element, vm_value *result);
static int reflect_enum_get(struct vm_realm *realm, const struct reflect_row *row, struct dom_element *element, vm_value *result);
static int reflect_number_get(const struct reflect_row *row, const struct dom_element *element, vm_value *result);
static int reflect_text_set(struct vm_realm *realm, const struct reflect_row *row, struct dom_element *element, vm_value value);
static int reflect_long_set(struct vm_realm *realm, const struct reflect_row *row, struct dom_element *element, vm_value value);

/*
 * Defines the reflected members of an interface (a BIND_ index) on its
 * prototype, to be made when first read.  An interface with none is left as
 * it is.  0, or EINVAL or ENOMEM.
 */
int
bind_define_reflections(
	struct bind_window *window,
	struct vm_object *prototype,
	int interface)
{
	size_t first;
	size_t end;
	int error;

	/* Finds the interface's first row; its rows stand together. */
	for (first = 0; first < REFLECT_ROW_COUNT; first++) {
		if (reflect_rows[first].interface == interface)
			break;
	}

	/* An interface with no row has nothing to define. */
	if (first == REFLECT_ROW_COUNT)
		return 0;

	/* Finds the end of the interface's run of rows. */
	for (end = first + 1U; end < REFLECT_ROW_COUNT; end++) {
		if (reflect_rows[end].interface != interface)
			break;
	}

	/* Puts the run's accessors on the prototype, each made when first read. */
	error = vm_object_add_lazy_accessors(window->realm->heap, prototype, window->realm, BIND_LAZY_REFLECT + (uint32_t)first, (uint32_t)(end - first),
	    reflect_key, (void *)&reflect_rows[first], VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_ENUMERABLE);
	if (error != 0)
		return error;

	/* Succeeded: the interface's reflected members are on the prototype. */
	return 0;
}

/*
 * Makes the accessor of one reflected member when it is first read: the
 * number is the member's place in the table.  A number past the table makes
 * none.
 */
int
bind_reflect_lazy_make(
	struct vm_realm *realm,
	uint32_t number,
	vm_value *value)
{
	const struct reflect_row *row;
	vm_value getter;
	struct vm_function *setter;
	struct vm_accessor *accessor;
	char name[REFLECT_NAME_SIZE];
	size_t mark;
	vm_value data;

	/* A number past the table names no member. */
	*value = VM_VALUE_UNDEFINED;
	if (number >= REFLECT_ROW_COUNT)
		return 0;

	/* The row the accessor's two functions keep. */
	row = &reflect_rows[number];
	data = vm_value_int32((int32_t)number);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &getter);

	/* Makes the getter, named as browsers name it. */
	snprintf(name, sizeof(name), "get %s", row->member);
	getter = vm_value_cell(vm_function_create_native(realm, name, 0, reflect_get));
	if (getter == VM_VALUE_EMPTY) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	vm_function_of(getter)->data = data;

	/* Makes the setter. */
	snprintf(name, sizeof(name), "set %s", row->member);
	setter = vm_function_create_native(realm, name, 1, reflect_set);
	if (setter == NULL) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	setter->data = data;

	/* Makes the accessor cell of the two. */
	accessor = vm_accessor_create(realm->heap, getter, vm_value_cell(setter));
	if (accessor == NULL) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	*value = vm_value_cell(accessor);

	/* Succeeded: the accessor is made. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* Reads a reflected member of the receiver (the getter of every row). */
static int
reflect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct reflect_row *row;
	struct dom_element *element;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The accessor's row, and the receiver, which must be of its interface. */
	*result = VM_VALUE_UNDEFINED;
	row = reflect_callee_row(realm);
	error = reflect_this(realm, row, this_value, &element);
	if (error != 0)
		return error;

	/* The kind of the row decides how the attribute reads. */
	switch (row->kind) {
	case REFLECT_STR:
	case REFLECT_STRNULL:
		error = bind_reflection_get(realm, this_value, element->tag, row->attribute, result);
		break;
	case REFLECT_NSTR:
		error = reflect_text_get(row, element, result);
		break;
	case REFLECT_BOOL:
		error = bind_reflection_bool_get(realm, this_value, element->tag, row->attribute, result);
		break;
	case REFLECT_URL:
		error = bind_reflect_url_get(realm, this_value, element->tag, row->attribute, result);
		break;
	case REFLECT_ENUM:
		error = reflect_enum_get(realm, row, element, result);
		break;
	case REFLECT_ULONG:
		error = bind_reflection_ulong_get(realm, this_value, element->tag, row->attribute, (uint32_t)row->fallback, result);
		break;
	default:
		error = reflect_number_get(row, element, result);
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the member's value is reported. */
	return 0;
}

/* Writes a reflected member of the receiver (the setter of every row). */
static int
reflect_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct reflect_row *row;
	struct dom_element *element;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The accessor's row, and the receiver, which is checked before the value is converted. */
	*result = VM_VALUE_UNDEFINED;
	row = reflect_callee_row(realm);
	error = reflect_this(realm, row, this_value, &element);
	if (error != 0)
		return error;

	/* The kind of the row decides how the value writes the attribute. */
	switch (row->kind) {
	case REFLECT_STR:
	case REFLECT_ENUM:
		error = bind_reflection_set(realm, this_value, element->tag, row->attribute, args, count);
		break;
	case REFLECT_STRNULL:
	case REFLECT_NSTR:
		error = reflect_text_set(realm, row, element, js_argument(args, count, 0));
		break;
	case REFLECT_BOOL:
		error = bind_reflection_bool_set(realm, this_value, element->tag, row->attribute, args, count);
		break;
	case REFLECT_URL:
		error = bind_reflect_url_set(realm, this_value, element->tag, row->attribute, args, count, result);
		break;
	case REFLECT_ULONG:
	case REFLECT_CLAMP:
		error = bind_reflection_ulong_set(realm, this_value, element->tag, row->attribute, (uint32_t)row->fallback, args, count);
		break;
	default:
		error = reflect_long_set(realm, row, element, js_argument(args, count, 0));
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the content attribute holds the value. */
	return 0;
}

/* Gives the key of a row's member, for the accessors added to a prototype (the context is the interface's first row). */
static int
reflect_key(
	struct vm_heap *heap,
	void *context,
	uint32_t index,
	vm_value *key)
{
	const struct reflect_row *rows;

	/* The member's name as a property key. */
	rows = context;
	*key = vm_key_from_ascii(heap, rows[index].member);
	if (*key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* Succeeded: the key. */
	return 0;
}

/* The row of the accessor function that is being called. */
static const struct reflect_row *
reflect_callee_row(
	struct vm_realm *realm)
{
	int32_t number;

	/* The function keeps its row's place in the table. */
	number = vm_value_as_int32(js_builtin_callee(realm)->data);

	/* Succeeded: the row of the number. */
	return &reflect_rows[number];
}

/* Rejects a receiver that is not an element of the row's interface. */
static int
reflect_this(
	struct vm_realm *realm,
	const struct reflect_row *row,
	vm_value receiver,
	struct dom_element **element)
{
	struct dom_node *node;
	int interface;
	int branded;
	int error;

	/* Only an element's node can be a receiver. */
	*element = NULL;
	node = bind_node_of(receiver);
	branded = 0;
	if (node != NULL && node->type == DOM_ELEMENT) {
		/* Element's members are every element's; the others are of one interface. */
		if (row->interface == BIND_ELEMENT) {
			branded = 1;
		} else {
			interface = bind_node_interface_index(node);
			if (interface == row->interface)
				branded = 1;
		}
	}

	/* A foreign receiver throws, as a member of an interface does. */
	if (!branded) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* A host that failed to publish the exception still cannot admit this receiver. */
		return EINVAL;
	}
	*element = (struct dom_element *)node;

	/* Succeeded: the caller may read or update this element's content attributes. */
	return 0;
}

/* Reads a member that is null without its attribute. */
static int
reflect_text_get(
	const struct reflect_row *row,
	const struct dom_element *element,
	vm_value *result)
{
	struct vm_string *attribute;

	/* The attribute's own text, or null when the element has none. */
	attribute = dom_attribute_ascii(element, row->attribute);
	if (attribute == NULL)
		*result = VM_VALUE_NULL;
	else
		*result = vm_value_cell(attribute);

	/* Succeeded: the text or null. */
	return 0;
}

/* Reads a member limited to known keywords: the one the attribute names, else the row's default. */
static int
reflect_enum_get(
	struct vm_realm *realm,
	const struct reflect_row *row,
	struct dom_element *element,
	vm_value *result)
{
	struct vm_string *attribute;
	unsigned index;
	unsigned chosen;
	int matches;
	int error;

	/* A missing attribute reads as the first keyword. */
	attribute = dom_attribute_ascii(element, row->attribute);
	chosen = 0U;

	/* An attribute that names no keyword reads as the row's default for an unknown value. */
	if (attribute != NULL) {
		chosen = (unsigned)row->fallback;
		for (index = 0U; row->keywords[index] != NULL; index++) {
			matches = bind_reflection_equal_folded(attribute, row->keywords[index]);
			if (matches) {
				chosen = index;
				break;
			}
		}
	}

	/* Publishes the canonical keyword without changing the content attribute. */
	error = bind_string(realm, row->keywords[chosen], result);
	if (error != 0)
		return error;

	/* Succeeded: the keyword names the attribute's state. */
	return 0;
}

/* Reads a member that is a signed number (LONG), a clamped one (CLAMP) or a loop count (LOOP). */
static int
reflect_number_get(
	const struct reflect_row *row,
	const struct dom_element *element,
	vm_value *result)
{
	struct vm_string *attribute;
	uint32_t magnitude;
	int64_t number;
	int negative;
	int digits;

	/* Without a number the row's default stands. */
	number = row->fallback;
	attribute = dom_attribute_ascii(element, row->attribute);
	digits = 0;
	negative = 0;
	magnitude = 0U;
	if (attribute != NULL)
		digits = bind_reflection_parse_integer(attribute, &negative, &magnitude);

	/* The kind decides which numbers are in range. */
	if (digits) {
		switch (row->kind) {
		case REFLECT_LONG:
			/* A signed 32-bit number, else the default stands. */
			if (negative && magnitude <= 2147483648U)
				number = -(int64_t)magnitude;
			else if (!negative && magnitude <= 2147483647U)
				number = magnitude;
			break;
		case REFLECT_CLAMP:
			/* A negative number is no non-negative integer; -0 is 0. */
			if (negative && magnitude != 0U)
				break;
			number = magnitude;

			/* The number is held within the row's bounds. */
			if (number < row->low)
				number = row->low;
			else if (number > row->high)
				number = row->high;
			break;
		default:
			/* A loop count is -1 or positive. */
			if (negative && magnitude == 1U)
				number = -1;
			else if (!negative && magnitude != 0U && magnitude <= 2147483647U)
				number = magnitude;
			break;
		}
	}

	/* Succeeded: the number is within the range of an int32. */
	*result = vm_value_int32((int32_t)number);
	return 0;
}

/* Writes a member whose null (and for NSTR undefined) means something other than its text. */
static int
reflect_text_set(
	struct vm_realm *realm,
	const struct reflect_row *row,
	struct dom_element *element,
	vm_value value)
{
	int error;

	/* NSTR removes the attribute for null and undefined; STRNULL writes "" for null. */
	if (row->kind == REFLECT_NSTR && (value == VM_VALUE_NULL || value == VM_VALUE_UNDEFINED)) {
		error = bind_reflection_store(realm, element, row->attribute, NULL);
	} else if (row->kind == REFLECT_STRNULL && value == VM_VALUE_NULL) {
		error = bind_reflection_store(realm, element, row->attribute, "");
	} else {
		/* Anything else is converted as a DOMString and written. */
		error = bind_reflection_write(realm, element, row->attribute, value);
	}
	if (error != 0)
		return error;

	/* Succeeded: the attribute follows the value. */
	return 0;
}

/* Writes a signed number (LONG) or a loop count (LOOP), which refuses 0 and numbers below -1. */
static int
reflect_long_set(
	struct vm_realm *realm,
	const struct reflect_row *row,
	struct dom_element *element,
	vm_value value)
{
	char digits[16];
	char message[REFLECT_MESSAGE_SIZE];
	int32_t number;
	int error;

	/* Converts as a long, which may run user code. */
	error = vm_to_int32(realm, value, &number);
	if (error != 0)
		return error;

	/* A loop count is -1 or positive. */
	if (row->kind == REFLECT_LOOP && (number == 0 || number < -1)) {
		snprintf(message, sizeof(message), "Failed to set the 'loop' property on 'HTMLMarqueeElement': The provided value (%d) is neither positive nor -1.", (int)number);
		error = bind_throw_dom(realm, "IndexSizeError", message);
		if (error != 0)
			return error;

		/* A host that failed to publish the exception still refuses the value. */
		return EINVAL;
	}

	/* Writes the decimal digits. */
	snprintf(digits, sizeof(digits), "%d", (int)number);
	error = bind_reflection_store(realm, element, row->attribute, digits);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the digits. */
	return 0;
}
