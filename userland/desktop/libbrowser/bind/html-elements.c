/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interfaces of the HTML elements that have few members of the binding's
 * own or none (they inherit the rest from HTMLElement), and the choice of an
 * HTML element's interface from its tag.
 */

#include "bind/internal.h"

#include <errno.h>

static int html_fieldset_type_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int html_element_this(struct vm_realm *realm, vm_value receiver, int tag, struct dom_element **out);
static int html_cell_index_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int html_title_text_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int marquee_start(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int marquee_stop(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int html_title_text_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* The members of HTMLTableCellElement and HTMLTitleElement.  Constant for the program's life. */
static const struct bind_attribute table_cell_attributes[] = {
	{ "cellIndex", html_cell_index_get, NULL },
	{ NULL, NULL, NULL }
};

static const struct bind_attribute title_attributes[] = {
	{ "text", html_title_text_get, html_title_text_set },
	{ NULL, NULL, NULL }
};

/*
 * The interfaces, in the order of enum bind_interface_index.  Each table is
 * constant for the life of the program, and has no constructor (a script
 * cannot make one with new).
 */
const struct bind_interface bind_html_body_element_interface = {
	"HTMLBodyElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_br_element_interface = {
	"HTMLBRElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_data_element_interface = {
	"HTMLDataElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

static const struct bind_attribute data_list_attributes[] = {
	{ "options", bind_datalist_options, NULL },
	{ NULL, NULL, NULL }
};

const struct bind_interface bind_html_data_list_element_interface = {
	"HTMLDataListElement", BIND_HTML_ELEMENT, 0, NULL, data_list_attributes, NULL, NULL
};

const struct bind_interface bind_html_directory_element_interface = {
	"HTMLDirectoryElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_div_element_interface = {
	"HTMLDivElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_dlist_element_interface = {
	"HTMLDListElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

/* An embed tells the SVG document it shows, as an object does. */
static const struct bind_operation embed_operations[] = {
	{ "getSVGDocument", 0, bind_embed_svg_document },
	{ NULL, 0, NULL }
};

const struct bind_interface bind_html_embed_element_interface = {
	"HTMLEmbedElement", BIND_HTML_ELEMENT, 0, NULL, NULL, embed_operations, NULL
};

static const struct bind_attribute field_set_attributes[] = {
	{ "form", bind_fieldset_form_get, NULL },
	{ "elements", bind_fieldset_elements, NULL },
	{ "type", html_fieldset_type_get, NULL },
	{ NULL, NULL, NULL }
};

const struct bind_interface bind_html_field_set_element_interface = {
	"HTMLFieldSetElement", BIND_HTML_ELEMENT, 0, NULL, field_set_attributes, NULL, NULL
};

const struct bind_interface bind_html_font_element_interface = {
	"HTMLFontElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_frame_element_interface = {
	"HTMLFrameElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_frame_set_element_interface = {
	"HTMLFrameSetElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_head_element_interface = {
	"HTMLHeadElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_heading_element_interface = {
	"HTMLHeadingElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_hr_element_interface = {
	"HTMLHRElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_html_element_interface = {
	"HTMLHtmlElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

static const struct bind_attribute legend_attributes[] = {
	{ "form", bind_legend_form_get, NULL },
	{ NULL, NULL, NULL }
};

const struct bind_interface bind_html_legend_element_interface = {
	"HTMLLegendElement", BIND_HTML_ELEMENT, 0, NULL, legend_attributes, NULL, NULL
};

const struct bind_interface bind_html_li_element_interface = {
	"HTMLLIElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

static const struct bind_operation marquee_operations[] = {
	{ "start", 0, marquee_start },
	{ "stop", 0, marquee_stop },
	{ NULL, 0, NULL }
};

const struct bind_interface bind_html_marquee_element_interface = {
	"HTMLMarqueeElement", BIND_HTML_ELEMENT, 0, NULL, NULL, marquee_operations, NULL
};

const struct bind_interface bind_html_menu_element_interface = {
	"HTMLMenuElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

static const struct bind_attribute meter_attributes[] = {
	{ "labels", bind_meter_labels_get, NULL },
	{ NULL, NULL, NULL }
};

const struct bind_interface bind_html_meter_element_interface = {
	"HTMLMeterElement", BIND_HTML_ELEMENT, 0, NULL, meter_attributes, NULL, NULL
};

const struct bind_interface bind_html_mod_element_interface = {
	"HTMLModElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_olist_element_interface = {
	"HTMLOListElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

static const struct bind_attribute output_attributes[] = {
	{ "htmlFor", bind_output_for_list_get, bind_output_for_list_set },
	{ "form", bind_output_form_get, NULL },
	{ "type", bind_output_type_get, NULL },
	{ "defaultValue", bind_output_default_value_get, bind_output_default_value_set },
	{ "value", bind_output_value_get, bind_output_value_set },
	{ "labels", bind_output_labels_get, NULL },
	{ NULL, NULL, NULL }
};

const struct bind_interface bind_html_output_element_interface = {
	"HTMLOutputElement", BIND_HTML_ELEMENT, 0, NULL, output_attributes, NULL, NULL
};

const struct bind_interface bind_html_paragraph_element_interface = {
	"HTMLParagraphElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_param_element_interface = {
	"HTMLParamElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_picture_element_interface = {
	"HTMLPictureElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_pre_element_interface = {
	"HTMLPreElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

static const struct bind_attribute progress_attributes[] = {
	{ "labels", bind_progress_labels_get, NULL },
	{ NULL, NULL, NULL }
};

const struct bind_interface bind_html_progress_element_interface = {
	"HTMLProgressElement", BIND_HTML_ELEMENT, 0, NULL, progress_attributes, NULL, NULL
};

const struct bind_interface bind_html_quote_element_interface = {
	"HTMLQuoteElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_span_element_interface = {
	"HTMLSpanElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_table_cell_element_interface = {
	"HTMLTableCellElement", BIND_HTML_ELEMENT, 0, NULL, table_cell_attributes, NULL, NULL
};

const struct bind_interface bind_html_table_col_element_interface = {
	"HTMLTableColElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_time_element_interface = {
	"HTMLTimeElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_title_element_interface = {
	"HTMLTitleElement", BIND_HTML_ELEMENT, 0, NULL, title_attributes, NULL, NULL
};

const struct bind_interface bind_html_track_element_interface = {
	"HTMLTrackElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_ulist_element_interface = {
	"HTMLUListElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

const struct bind_interface bind_html_unknown_element_interface = {
	"HTMLUnknownElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

/*
 * Reports the interface of a known tag's element that has a table of its
 * own, or BIND_HTML_ELEMENT for a tag that has none.
 */
static int
html_tag_interface(
	int tag)
{
	/* The tag decides. */
	switch (tag) {
	case DOM_TAG_BASE:
		return BIND_HTML_BASE_ELEMENT;
	case DOM_TAG_BODY:
		return BIND_HTML_BODY_ELEMENT;
	case DOM_TAG_BR:
		return BIND_HTML_BR_ELEMENT;
	case DOM_TAG_DATA:
		return BIND_HTML_DATA_ELEMENT;
	case DOM_TAG_DATALIST:
		return BIND_HTML_DATA_LIST_ELEMENT;
	case DOM_TAG_DIR:
		return BIND_HTML_DIRECTORY_ELEMENT;
	case DOM_TAG_DIV:
		return BIND_HTML_DIV_ELEMENT;
	case DOM_TAG_DL:
		return BIND_HTML_DLIST_ELEMENT;
	case DOM_TAG_EMBED:
		return BIND_HTML_EMBED_ELEMENT;
	case DOM_TAG_FIELDSET:
		return BIND_HTML_FIELD_SET_ELEMENT;
	case DOM_TAG_FONT:
		return BIND_HTML_FONT_ELEMENT;
	case DOM_TAG_FRAME:
		return BIND_HTML_FRAME_ELEMENT;
	case DOM_TAG_FRAMESET:
		return BIND_HTML_FRAME_SET_ELEMENT;
	case DOM_TAG_HEAD:
		return BIND_HTML_HEAD_ELEMENT;
	case DOM_TAG_H1:
	case DOM_TAG_H2:
	case DOM_TAG_H3:
	case DOM_TAG_H4:
	case DOM_TAG_H5:
	case DOM_TAG_H6:
		return BIND_HTML_HEADING_ELEMENT;
	case DOM_TAG_HR:
		return BIND_HTML_HR_ELEMENT;
	case DOM_TAG_HTML:
		return BIND_HTML_HTML_ELEMENT;
	case DOM_TAG_LEGEND:
		return BIND_HTML_LEGEND_ELEMENT;
	case DOM_TAG_LI:
		return BIND_HTML_LI_ELEMENT;
	case DOM_TAG_MAP:
		return BIND_HTML_MAP_ELEMENT;
	case DOM_TAG_MARQUEE:
		return BIND_HTML_MARQUEE_ELEMENT;
	case DOM_TAG_MENU:
		return BIND_HTML_MENU_ELEMENT;
	case DOM_TAG_METER:
		return BIND_HTML_METER_ELEMENT;
	case DOM_TAG_DEL:
	case DOM_TAG_INS:
		return BIND_HTML_MOD_ELEMENT;
	case DOM_TAG_OL:
		return BIND_HTML_OLIST_ELEMENT;
	case DOM_TAG_OUTPUT:
		return BIND_HTML_OUTPUT_ELEMENT;
	case DOM_TAG_P:
		return BIND_HTML_PARAGRAPH_ELEMENT;
	case DOM_TAG_PARAM:
		return BIND_HTML_PARAM_ELEMENT;
	case DOM_TAG_PICTURE:
		return BIND_HTML_PICTURE_ELEMENT;
	case DOM_TAG_PRE:
	case DOM_TAG_LISTING:
	case DOM_TAG_XMP:
		return BIND_HTML_PRE_ELEMENT;
	case DOM_TAG_PROGRESS:
		return BIND_HTML_PROGRESS_ELEMENT;
	case DOM_TAG_BLOCKQUOTE:
	case DOM_TAG_Q:
		return BIND_HTML_QUOTE_ELEMENT;
	case DOM_TAG_SLOT:
		return BIND_HTML_SLOT_ELEMENT;
	case DOM_TAG_SOURCE:
		return BIND_HTML_SOURCE_ELEMENT;
	case DOM_TAG_SPAN:
		return BIND_HTML_SPAN_ELEMENT;
	case DOM_TAG_TD:
	case DOM_TAG_TH:
		return BIND_HTML_TABLE_CELL_ELEMENT;
	case DOM_TAG_COL:
	case DOM_TAG_COLGROUP:
		return BIND_HTML_TABLE_COL_ELEMENT;
	case DOM_TAG_TIME:
		return BIND_HTML_TIME_ELEMENT;
	case DOM_TAG_TITLE:
		return BIND_HTML_TITLE_ELEMENT;
	case DOM_TAG_TRACK:
		return BIND_HTML_TRACK_ELEMENT;
	case DOM_TAG_UL:
		return BIND_HTML_ULIST_ELEMENT;

	/* The obsolete elements the platform no longer gives an interface of their own. */
	case DOM_TAG_APPLET:
	case DOM_TAG_BGSOUND:
	case DOM_TAG_BLINK:
	case DOM_TAG_ISINDEX:
	case DOM_TAG_KEYGEN:
	case DOM_TAG_MENUITEM:
	case DOM_TAG_MULTICOL:
	case DOM_TAG_NEXTID:
	case DOM_TAG_SPACER:

	/* The elements of the foreign vocabularies, which mean nothing in the HTML namespace. */
	case DOM_TAG_ANNOTATION_XML:
	case DOM_TAG_DESC:
	case DOM_TAG_FOREIGNOBJECT:
	case DOM_TAG_IMAGE:
	case DOM_TAG_MALIGNMARK:
	case DOM_TAG_MATH:
	case DOM_TAG_MGLYPH:
	case DOM_TAG_MI:
	case DOM_TAG_MN:
	case DOM_TAG_MO:
	case DOM_TAG_MS:
	case DOM_TAG_MTEXT:
	case DOM_TAG_SVG:
		return BIND_HTML_UNKNOWN_ELEMENT;
	default:
		break;
	}

	/* Every other known tag is a plain HTMLElement. */
	return BIND_HTML_ELEMENT;
}

/*
 * Chooses the interface of an element in the HTML namespace that has no
 * native interface of its own (node.c's other cases come first).  The
 * element's local name must be exactly its tag's name: an element of an
 * upper case name made with createElementNS is unknown.  A name that is
 * not a known tag is a custom element's (HTMLElement) when it is a valid
 * custom element name, and an unknown element's otherwise.
 */
int
bind_html_interface_of(
	const struct dom_element *element)
{
	const char *name;
	int same;

	/* A name that is not a known tag. */
	if (element->tag == DOM_TAG_UNKNOWN) {
		same = dom_custom_name(element->local_name);
		if (same)
			return BIND_HTML_ELEMENT;
		return BIND_HTML_UNKNOWN_ELEMENT;
	}

	/* A known tag only by its exact lower case local name. */
	name = dom_tag_name(element->tag);
	same = vm_string_equal_ascii(element->local_name, name);
	if (!same)
		return BIND_HTML_UNKNOWN_ELEMENT;

	/* Succeeded: the tag's table. */
	return html_tag_interface(element->tag);
}

/* A fieldset's type is "fieldset". */
static int
html_fieldset_type_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *type;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver is a fieldset. */
	status = html_element_this(realm, receiver, DOM_TAG_FIELDSET, &element);
	if (status != 0)
		return status;
	type = vm_atom_from_ascii(realm->heap, "fieldset");
	if (type == NULL)
		return ENOMEM;

	/* Succeeded: the type. */
	*result = vm_value_cell(type);
	return 0;
}

/* start(): a marquee that was stopped goes on from where it is. */
static int
marquee_start(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The marquee. */
	*result = VM_VALUE_UNDEFINED;
	status = html_element_this(realm, receiver, DOM_TAG_MARQUEE, &element);
	if (status != 0)
		return status;
	if (element->marquee_state != DOM_MARQUEE_STOPPED)
		return 0;

	/* Its time began as long ago as it had run. */
	window = bind_window_of(realm);
	element->marquee_state = DOM_MARQUEE_RUNNING;
	element->marquee_time = window->now - element->marquee_time;
	bind_scroll_motion_begin(&element->node);

	/* Succeeded: it moves with the next frame. */
	return 0;
}

/* stop(): a marquee stays where it is until start(). */
static int
marquee_stop(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The marquee. */
	*result = VM_VALUE_UNDEFINED;
	status = html_element_this(realm, receiver, DOM_TAG_MARQUEE, &element);
	if (status != 0)
		return status;
	if (element->marquee_state == DOM_MARQUEE_STOPPED)
		return 0;

	/* How long it has run (nothing when no frame has moved it yet). */
	window = bind_window_of(realm);
	if (element->marquee_state == DOM_MARQUEE_RUNNING)
		element->marquee_time = window->now - element->marquee_time;
	element->marquee_state = DOM_MARQUEE_STOPPED;

	/* Succeeded: it stays. */
	return 0;
}

/* cellIndex: the cell's place among its row's cells, or -1 outside a row. */
static int
html_cell_index_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *walk;
	struct dom_element *element;
	int32_t index;
	int cell;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a td or a th of HTML is a cell. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	element = node->type == DOM_ELEMENT ? (struct dom_element *)node : NULL;
	if (element == NULL || element->ns != DOM_NS_HTML || (element->tag != DOM_TAG_TD && element->tag != DOM_TAG_TH)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A cell outside a row has no index. */
	index = -1;
	if (node->parent != NULL && dom_element_is(node->parent, DOM_NS_HTML, DOM_TAG_TR)) {
		/* Count the cells before it. */
		index = 0;
		for (walk = node->previous; walk != NULL; walk = walk->previous) {
			cell = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_TD) || dom_element_is(walk, DOM_NS_HTML, DOM_TAG_TH);
			if (cell)
				index++;
		}
	}

	/* Succeeded: the index. */
	*result = vm_value_int32(index);
	return 0;
}

/* title.text: the data of the element's child Text nodes. */
static int
html_title_text_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The title element. */
	status = html_element_this(realm, receiver, DOM_TAG_TITLE, &element);
	if (status != 0)
		return status;

	/* Its child text, not that of child elements. */
	wb_units_init(&units);
	status = bind_child_text_content(&element->node, &units);
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the text. */
	return 0;
}

/* title.text's setter: one Text node replaces the children, as textContent does. */
static int
html_title_text_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	struct wb_units units;
	size_t index;
	uint16_t unit;
	int status;

	/* The title element, then the string. */
	*result = VM_VALUE_UNDEFINED;
	status = html_element_this(realm, receiver, DOM_TAG_TITLE, &element);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &text);
	if (status != 0)
		return status;

	/* Its units, copied before the change allocates. */
	wb_units_init(&units);
	for (index = 0; index < text->length && status == 0; index++) {
		unit = vm_string_at(text, index);
		status = wb_units_append(&units, &unit, 1);
	}
	if (status == 0)
		status = bind_replace_all_text(realm, &element->node, units.data, units.length);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the text is in place. */
	return 0;
}

/* Finds the HTML element of a tag a getter or a method is called on, or throws an illegal invocation. */
static int
html_element_this(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	struct dom_element **out)
{
	struct dom_node *node;
	struct dom_element *element;
	const char *name;
	int actual;
	int same;
	int status;

	/* An HTML element of the tag, by its exact local name. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	actual = 0;
	element = NULL;
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		name = dom_tag_name(tag);
		same = vm_string_equal_ascii(element->local_name, name);
		actual = element->ns == DOM_NS_HTML && element->tag == tag && same;
	}
	if (!actual) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element. */
	*out = element;
	return 0;
}
