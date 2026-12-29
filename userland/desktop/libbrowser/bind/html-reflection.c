/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Reflects scoped base, button, label, meta and object attributes on actual interfaces. */

#include "bind/internal.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Native function names must be declared before registry initializers use them. */
static int button_type_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int button_type_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int button_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int button_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int label_for_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int label_for_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int label_control_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int meta_http_equiv_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int meta_http_equiv_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_data_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_data_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

static void reflection_url_release(struct net_url *base, struct net_url *parsed, struct wb_buffer *raw, struct wb_buffer *serialized);
static int reflection_fallback_base(struct dom_document *document, struct net_url *base);
static int reflection_base_record(struct dom_document *document, const struct dom_element *element, const char *href, int refused, const char *violation);
static int reflection_base_policy(struct dom_document *document, const struct dom_element *element, const char *href, const struct net_url *url, int *refused);
static int reflection_url_text(struct vm_realm *realm, struct dom_element *element, struct vm_string *attribute, int fallback, vm_value *result);
static int reflection_scalar(struct vm_realm *realm, struct vm_string *text, struct vm_string **scalar);
static int reflection_this(struct vm_realm *realm, vm_value receiver, int tag, struct dom_element **element);
static int reflection_enum_get(struct vm_realm *realm, vm_value receiver, int tag, const char *name, const char *const *keywords, vm_value *result);
static int reflection_parse_ulong(const struct vm_string *text, uint32_t *number);
static int reflection_set_null_empty(struct vm_realm *realm, vm_value receiver, int tag, const char *name, const vm_value *args, unsigned count);

/* A reflected [LegacyNullToEmptyString] string attribute: null writes the empty string. */
#define REFLECT_STRING_NULL_EMPTY(linkage, function, tag, attribute) \
	linkage int function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflection_get(realm, this_value, tag, attribute, result); \
	} \
	linkage int function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = reflection_set_null_empty(realm, this_value, tag, attribute, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

/* A reflected boolean attribute: presence is true, and setting adds the empty attribute or removes it. */
#define REFLECT_BOOLEAN(linkage, function, tag, attribute) \
	linkage int function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflection_bool_get(realm, this_value, tag, attribute, result); \
	} \
	linkage int function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = bind_reflection_bool_set(realm, this_value, tag, attribute, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

/* A reflected enumerated attribute limited to known keywords; the first keyword in the list is the missing and invalid default. */
#define REFLECT_ENUMERATED(linkage, function, tag, attribute, keywords) \
	linkage int function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return reflection_enum_get(realm, this_value, tag, attribute, keywords, result); \
	} \
	linkage int function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = bind_reflection_set(realm, this_value, tag, attribute, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

/* The members with which a submit button (tag is DOM_TAG_BUTTON or DOM_TAG_INPUT) overrides its form's action, method, enctype, target and novalidate. */
#define REFLECT_SUBMITTER(linkage, prefix, tag) \
	REFLECT_URL(linkage, prefix##_form_action, tag, "formaction") \
	REFLECT_ENUMERATED(linkage, prefix##_form_method, tag, "formmethod", submitter_methods) \
	REFLECT_ENUMERATED(linkage, prefix##_form_enctype, tag, "formenctype", submitter_enctypes) \
	REFLECT_STRING(linkage, prefix##_form_target, tag, "formtarget") \
	REFLECT_BOOLEAN(linkage, prefix##_form_no_validate, tag, "formnovalidate")

/* A reflected unsigned long attribute: absent or unparseable reads as zero. */
#define REFLECT_ULONG(linkage, function, tag, attribute) \
	linkage int function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflection_ulong_get(realm, this_value, tag, attribute, 0U, result); \
	} \
	linkage int function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = bind_reflection_ulong_set(realm, this_value, tag, attribute, 0U, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

/* A reflected URL attribute: the getter resolves against the document base. */
#define REFLECT_URL(linkage, function, tag, attribute) \
	linkage int function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflect_url_get(realm, this_value, tag, attribute, result); \
	} \
	linkage int function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		return bind_reflect_url_set(realm, this_value, tag, attribute, args, count, result); \
	}

/* A reflected string attribute of any one tag. */
#define REFLECT_STRING(linkage, function, tag, attribute) \
	linkage int function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflection_get(realm, this_value, tag, attribute, result); \
	} \
	linkage int function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = bind_reflection_set(realm, this_value, tag, attribute, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

/* A submit button's method and encoding: the empty keyword is what one without the attribute reads as. */
static const char *const submitter_methods[] = { "", "get", "post", "dialog", NULL };
static const char *const submitter_enctypes[] = { "", "application/x-www-form-urlencoded", "multipart/form-data", "text/plain", NULL };
REFLECT_SUBMITTER(static, button, DOM_TAG_BUTTON)
REFLECT_SUBMITTER(, bind_input, DOM_TAG_INPUT)

/* Button type and value are content-attribute views, not activation state. */
static const struct bind_attribute button_attributes[] = {
	{ "type", button_type_get, button_type_set },
	{ "value", button_value_get, button_value_set },
	{ "form", bind_button_form_get, NULL },
	{ "labels", bind_button_labels_get, NULL },
	{ "formAction", button_form_action_get, button_form_action_set },
	{ "formEnctype", button_form_enctype_get, button_form_enctype_set },
	{ "formMethod", button_form_method_get, button_form_method_set },
	{ "formNoValidate", button_form_no_validate_get, button_form_no_validate_set },
	{ "formTarget", button_form_target_get, button_form_target_set },
	{ NULL, NULL, NULL }
};

/* A label's alias names its existing for content attribute. */
static const struct bind_attribute label_attributes[] = {
	{ "htmlFor", label_for_get, label_for_set },
	{ "control", label_control_get, NULL },
	{ "form", bind_label_form_get, NULL },
	{ NULL, NULL, NULL }
};

/* The object members that only reflect a content attribute. */
REFLECT_STRING(static, object_type, DOM_TAG_OBJECT, "type")
REFLECT_STRING(static, object_name, DOM_TAG_OBJECT, "name")
REFLECT_STRING(static, object_width, DOM_TAG_OBJECT, "width")
REFLECT_STRING(static, object_height, DOM_TAG_OBJECT, "height")
REFLECT_STRING(static, object_use_map, DOM_TAG_OBJECT, "usemap")
REFLECT_STRING(static, object_align, DOM_TAG_OBJECT, "align")
REFLECT_STRING(static, object_archive, DOM_TAG_OBJECT, "archive")
REFLECT_STRING_NULL_EMPTY(static, object_border, DOM_TAG_OBJECT, "border")
REFLECT_STRING(static, object_code, DOM_TAG_OBJECT, "code")
REFLECT_STRING(static, object_code_type, DOM_TAG_OBJECT, "codetype")
REFLECT_STRING(static, object_standby, DOM_TAG_OBJECT, "standby")
REFLECT_URL(static, object_code_base, DOM_TAG_OBJECT, "codebase")
REFLECT_BOOLEAN(static, object_declare, DOM_TAG_OBJECT, "declare")
REFLECT_ULONG(static, object_hspace, DOM_TAG_OBJECT, "hspace")
REFLECT_ULONG(static, object_vspace, DOM_TAG_OBJECT, "vspace")

/* An object data getter serializes a URL while its setter preserves scalar attribute text. */
static const struct bind_attribute object_attributes[] = {
	{ "data", object_data_get, object_data_set },
	{ "type", object_type_get, object_type_set },
	{ "name", object_name_get, object_name_set },
	{ "width", object_width_get, object_width_set },
	{ "height", object_height_get, object_height_set },
	{ "useMap", object_use_map_get, object_use_map_set },
	{ "align", object_align_get, object_align_set },
	{ "archive", object_archive_get, object_archive_set },
	{ "border", object_border_get, object_border_set },
	{ "code", object_code_get, object_code_set },
	{ "codeBase", object_code_base_get, object_code_base_set },
	{ "codeType", object_code_type_get, object_code_type_set },
	{ "declare", object_declare_get, object_declare_set },
	{ "hspace", object_hspace_get, object_hspace_set },
	{ "vspace", object_vspace_get, object_vspace_set },
	{ "standby", object_standby_get, object_standby_set },
	{ "contentDocument", bind_object_document, NULL },
	{ "contentWindow", bind_object_window, NULL },
	{ "form", bind_object_form_get, NULL },
	{ NULL, NULL, NULL }
};

/* Object SVG access reports only an actual loaded SVG Document. */
static const struct bind_operation object_operations[] = {
	{ "getSVGDocument", 0, bind_object_svg_document },
	{ NULL, 0, NULL }
};

/* Objects retain the normal HTML graph without implicitly creating a loaded document. */
const struct bind_interface bind_html_object_element_interface = {
	"HTMLObjectElement", BIND_HTML_ELEMENT, 0, NULL, object_attributes, object_operations, NULL
};

/* HTML buttons inherit ordinary HTML styling, events and node ownership. */
const struct bind_interface bind_html_button_element_interface = {
	"HTMLButtonElement", BIND_HTML_ELEMENT, 0, NULL, button_attributes, NULL, NULL
};

/* HTML labels inherit the ordinary HTMLElement graph. */
const struct bind_interface bind_html_label_element_interface = {
	"HTMLLabelElement", BIND_HTML_ELEMENT, 0, NULL, label_attributes, NULL, NULL
};

/* HTMLLinkElement's reflected attributes (a script that builds a link sets href and rel before inserting it). */
#define LINK_STRING(function, attribute) \
	static int link_##function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflection_get(realm, this_value, DOM_TAG_LINK, attribute, result); \
	} \
	static int link_##function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = bind_reflection_set(realm, this_value, DOM_TAG_LINK, attribute, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

LINK_STRING(rel, "rel")
LINK_STRING(media, "media")
LINK_STRING(type, "type")
LINK_STRING(as, "as")
LINK_STRING(cross_origin, "crossorigin")
LINK_STRING(integrity, "integrity")
LINK_STRING(hreflang, "hreflang")
LINK_STRING(sizes, "sizes")
LINK_STRING(image_srcset, "imagesrcset")
LINK_STRING(image_sizes, "imagesizes")
LINK_STRING(charset, "charset")
LINK_STRING(rev, "rev")
LINK_STRING(target, "target")

/* The fetch priority hints; a missing or invalid value is auto. */
static const char *const link_fetch_priorities[] = { "auto", "high", "low", NULL };
REFLECT_ENUMERATED(static, link_fetch_priority, DOM_TAG_LINK, "fetchpriority", link_fetch_priorities)

/* HTMLMetaElement's reflected attributes besides http-equiv; a content change reaches the pragma through the attribute hook. */
#define META_STRING(function, attribute) \
	static int meta_##function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflection_get(realm, this_value, DOM_TAG_META, attribute, result); \
	} \
	static int meta_##function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = bind_reflection_set(realm, this_value, DOM_TAG_META, attribute, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

META_STRING(name, "name")
META_STRING(content, "content")
META_STRING(media, "media")
META_STRING(scheme, "scheme")

/* Metadata reflects its raw content attributes, http-equiv through its httpEquiv alias. */
static const struct bind_attribute meta_attributes[] = {
	{ "name", meta_name_get, meta_name_set },
	{ "httpEquiv", meta_http_equiv_get, meta_http_equiv_set },
	{ "content", meta_content_get, meta_content_set },
	{ "media", meta_media_get, meta_media_set },
	{ "scheme", meta_scheme_get, meta_scheme_set },
	{ NULL, NULL, NULL }
};

/* HTML metadata inherits the ordinary HTMLElement graph. */
const struct bind_interface bind_html_meta_element_interface = {
	"HTMLMetaElement", BIND_HTML_ELEMENT, 0, NULL, meta_attributes, NULL, NULL
};

/* HTMLIFrameElement's reflected attributes besides src (a script that builds a frame sets them as properties). */
#define IFRAME_STRING(function, attribute) \
	int bind_iframe_##function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return bind_reflection_get(realm, this_value, DOM_TAG_IFRAME, attribute, result); \
	} \
	int bind_iframe_##function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		int error; \
		error = bind_reflection_set(realm, this_value, DOM_TAG_IFRAME, attribute, args, count); \
		if (error == 0) \
			*result = VM_VALUE_UNDEFINED; \
		return error; \
	}

IFRAME_STRING(name, "name")
IFRAME_STRING(frame_border, "frameborder")
IFRAME_STRING(scrolling, "scrolling")
IFRAME_STRING(width, "width")
IFRAME_STRING(height, "height")
IFRAME_STRING(allow, "allow")
IFRAME_STRING(align, "align")
REFLECT_STRING_NULL_EMPTY(, bind_iframe_margin_width, DOM_TAG_IFRAME, "marginwidth")
REFLECT_STRING_NULL_EMPTY(, bind_iframe_margin_height, DOM_TAG_IFRAME, "marginheight")
REFLECT_URL(, bind_iframe_long_desc, DOM_TAG_IFRAME, "longdesc")
REFLECT_BOOLEAN(, bind_iframe_allow_fullscreen, DOM_TAG_IFRAME, "allowfullscreen")

/* The loading modes; a missing or invalid value is eager. */
static const char *const iframe_loadings[] = { "eager", "lazy", NULL };
REFLECT_ENUMERATED(, bind_iframe_loading, DOM_TAG_IFRAME, "loading", iframe_loadings)

/* HTMLImageElement's reflected attributes besides src (the element's own state is in element.c). */
REFLECT_STRING(, bind_image_srcset, DOM_TAG_IMG, "srcset")
REFLECT_STRING(, bind_image_sizes, DOM_TAG_IMG, "sizes")

/* The loading modes; a missing or invalid value is eager. */
static const char *const image_loadings[] = { "eager", "lazy", NULL };
REFLECT_ENUMERATED(, bind_image_loading, DOM_TAG_IMG, "loading", image_loadings)

/* The decoding hints; a missing or invalid value is auto. */
static const char *const image_decodings[] = { "auto", "sync", "async", NULL };
REFLECT_ENUMERATED(, bind_image_decoding, DOM_TAG_IMG, "decoding", image_decodings)

/* HTMLSourceElement's reflected attributes. */
REFLECT_URL(static, source_src, DOM_TAG_SOURCE, "src")
REFLECT_STRING(static, source_srcset, DOM_TAG_SOURCE, "srcset")
REFLECT_STRING(static, source_sizes, DOM_TAG_SOURCE, "sizes")
REFLECT_STRING(static, source_media, DOM_TAG_SOURCE, "media")
REFLECT_STRING(static, source_type, DOM_TAG_SOURCE, "type")
REFLECT_ULONG(static, source_width, DOM_TAG_SOURCE, "width")
REFLECT_ULONG(static, source_height, DOM_TAG_SOURCE, "height")

static const struct bind_attribute source_attributes[] = {
	{ "src", source_src_get, source_src_set },
	{ "srcset", source_srcset_get, source_srcset_set },
	{ "sizes", source_sizes_get, source_sizes_set },
	{ "media", source_media_get, source_media_set },
	{ "type", source_type_get, source_type_set },
	{ "width", source_width_get, source_width_set },
	{ "height", source_height_get, source_height_set },
	{ NULL, NULL, NULL }
};

/* The HTMLSourceElement interface (the sources of a picture, a video and an audio). */
const struct bind_interface bind_html_source_element_interface = {
	"HTMLSourceElement", BIND_HTML_ELEMENT, 0, NULL, source_attributes, NULL, NULL
};

/* HTMLSlotElement's name. */
int
bind_slot_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return bind_reflection_get(realm, this_value, DOM_TAG_SLOT, "name", result);
}

/* Sets HTMLSlotElement's name. */
int
bind_slot_name_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	error = bind_reflection_set(realm, this_value, DOM_TAG_SLOT, "name", args, count);
	if (error == 0)
		*result = VM_VALUE_UNDEFINED;
	return error;
}

static int
link_href_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return bind_reflect_url_get(realm, this_value, DOM_TAG_LINK, "href", result);
}

static int
link_href_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	return bind_reflect_url_set(realm, this_value, DOM_TAG_LINK, "href", args, count, result);
}

static const struct bind_attribute link_attributes[] = {
	{ "href", link_href_get, link_href_set },
	{ "rel", link_rel_get, link_rel_set },
	{ "relList", bind_link_rel_list_get, bind_link_rel_list_set },
	{ "media", link_media_get, link_media_set },
	{ "type", link_type_get, link_type_set },
	{ "as", link_as_get, link_as_set },
	{ "crossOrigin", link_cross_origin_get, link_cross_origin_set },
	{ "integrity", link_integrity_get, link_integrity_set },
	{ "hreflang", link_hreflang_get, link_hreflang_set },
	{ "sizes", link_sizes_get, link_sizes_set },
	{ "fetchPriority", link_fetch_priority_get, link_fetch_priority_set },
	{ "imageSrcset", link_image_srcset_get, link_image_srcset_set },
	{ "imageSizes", link_image_sizes_get, link_image_sizes_set },
	{ "blocking", bind_script_blocking_get, bind_script_blocking_set },
	{ "charset", link_charset_get, link_charset_set },
	{ "rev", link_rev_get, link_rev_set },
	{ "target", link_target_get, link_target_set },
	{ "sheet", bind_cssom_link_sheet, NULL },
	{ NULL, NULL, NULL }
};

/* HTML links inherit the ordinary HTMLElement graph. */
const struct bind_interface bind_html_link_element_interface = {
	"HTMLLinkElement", BIND_HTML_ELEMENT, 0, NULL, link_attributes, NULL, NULL
};

/* Resolves a base element's href against the document's fallback base, with or without the attribute. */
static int
base_href_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	struct dom_element *element;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	error = reflection_this(realm, this_value, DOM_TAG_BASE, &element);
	if (error != 0)
		return error;
	return reflection_url_text(realm, element, dom_attribute_ascii(element, "href"), 1, result);
}

static int
base_href_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	return bind_reflect_url_set(realm, this_value, DOM_TAG_BASE, "href", args, count, result);
}

static int
base_target_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return bind_reflection_get(realm, this_value, DOM_TAG_BASE, "target", result);
}

static int
base_target_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result)
{
	int error;

	error = bind_reflection_set(realm, this_value, DOM_TAG_BASE, "target", args, count);
	if (error == 0)
		*result = VM_VALUE_UNDEFINED;
	return error;
}

static const struct bind_attribute base_attributes[] = {
	{ "href", base_href_get, base_href_set },
	{ "target", base_target_get, base_target_set },
	{ NULL, NULL, NULL }
};

/* HTML base elements inherit the ordinary HTMLElement graph. */
const struct bind_interface bind_html_base_element_interface = {
	"HTMLBaseElement", BIND_HTML_ELEMENT, 0, NULL, base_attributes, NULL, NULL
};


/*
 * Resolves a branded URL attribute against its actual owning Document.
 */
int
bind_reflect_url_get(
	struct vm_realm *realm,
	vm_value this_value,
	int tag,
	const char *name,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	struct wb_buffer url;
	int error;

	/* Rejects forged or foreign-tag receivers before reading any attribute. */
	error = reflection_this(realm, this_value, tag, &element);
	if (error != 0)
		return error;

	/* A submit button's action that is missing or empty is the document's own URL, which no base element changes. */
	attribute = dom_attribute_ascii(element, name);
	if ((attribute == NULL || attribute->length == 0) && strcmp(name, "formaction") == 0) {
		wb_buffer_init(&url);
		error = bind_document_url(element->node.document, 0, &url);
		if (error == 0)
			error = bind_string(realm, wb_buffer_string(&url), result);
		wb_buffer_release(&url);
		return error;
	}

	/* Absence is distinct from a present empty URL, which resolves against the base. */
	if (attribute == NULL) {
		error = bind_string(realm, "", result);
		if (error != 0)
			return error;

		/* Succeeded: no attribute means no URL to resolve. */
		return 0;
	}

	/* The attribute is present: resolves its text against the document base. */
	return reflection_url_text(realm, element, attribute, 0, result);
}

/*
 * Resolves attribute text (or the empty text, when there is none) against the document's base.
 */
static int
reflection_url_text(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vm_string *attribute,
	int fallback,
	vm_value *result)
{
	struct vm_string *text;
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer raw;
	struct wb_buffer serialized;
	int error;

	/* Initializes every owned C record before any fallible URL or text operation. */
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	wb_buffer_init(&raw);
	wb_buffer_init(&serialized);

	/* UTF-8 conversion replaces lone surrogates for the URL and its failure fallback; no attribute resolves the empty text. */
	if (attribute != NULL) {
		error = vm_string_to_utf8(attribute, &raw);
		if (error != 0) {
			reflection_url_release(&base, &parsed, &raw, &serialized);
			return error;
		}
	}

	/* The node's document supplies the base even through a foreign-realm getter; a base element's own href resolves against the fallback alone. */
	if (fallback)
		error = reflection_fallback_base(element->node.document, &base);
	else
		error = bind_reflection_base(element->node.document, &base);
	if (error != 0) {
		reflection_url_release(&base, &parsed, &raw, &serialized);
		return error;
	}

	/* Ordinary URL failure returns the scalar attribute; allocation failure remains an error. */
	error = net_url_parse(wb_buffer_string(&raw), raw.length, &base, &parsed);
	if (error == EINVAL) {
		error = 0;
		text = vm_string_from_utf8(realm->heap, wb_buffer_string(&raw), raw.length);
		if (text == NULL) {
			error = ENOMEM;
			reflection_url_release(&base, &parsed, &raw, &serialized);
			return error;
		}

		/* The unparseable spelling is still reflected as scalar text. */
		*result = vm_value_cell(text);
	} else {
		/* A non-syntax parser failure cannot be mistaken for the raw-URL fallback. */
		if (error != 0) {
			reflection_url_release(&base, &parsed, &raw, &serialized);
			return error;
		}

		/* Serializes the parsed record, retaining query and fragment. */
		error = net_url_serialize(&parsed, 0, &serialized);
		if (error != 0) {
			reflection_url_release(&base, &parsed, &raw, &serialized);
			return error;
		}

		/* The script string copies bytes before the temporary URL buffers are released. */
		text = vm_string_from_utf8(realm->heap, wb_buffer_string(&serialized), serialized.length);
		if (text == NULL) {
			error = ENOMEM;
			reflection_url_release(&base, &parsed, &raw, &serialized);
			return error;
		}

		/* Publishes the fully serialized URL without rewriting the content attribute. */
		*result = vm_value_cell(text);
	}

	/* Releases the temporary URL/text records after the script string copied its bytes. */
	reflection_url_release(&base, &parsed, &raw, &serialized);

	/* Succeeded: the caller sees the resolved URL or its scalar syntax-failure fallback. */
	return 0;
}

/*
 * Reflects a branded URL attribute after one scalar string conversion.  A
 * document that requires trusted values judges what an attribute that takes
 * one is given first.
 */
int
bind_reflect_url_set(
	struct vm_realm *realm,
	vm_value this_value,
	int tag,
	const char *attribute,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	struct vm_string *scalar;
	struct vm_string *name;
	struct vm_cell *roots[3];
	vm_value given;
	size_t mark;
	unsigned index;
	unsigned registered;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &given);

	/* Brands the actual node before a potentially reentrant argument conversion. */
	*result = VM_VALUE_UNDEFINED;
	error = reflection_this(realm, this_value, tag, &element);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The value given is judged by the rules of the element's window; script may run. */
	given = js_argument(args, count, 0);
	error = bind_trusted_property(realm, element, tag, attribute, &given);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Evaluates the user conversion exactly once and preserves its thrown value. */
	error = bind_to_string(realm, given, &text);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Retain the converted text, scalar result and attribute atom until publication. */
	roots[0] = &text->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	for (index = 0; index < 3U; index++) {
		error = vm_heap_add_root(realm->heap, &roots[index]);
		if (error != 0)
			goto cleanup;

		/* Cleanup owns only successfully registered slots. */
		registered++;
	}

	/* WebIDL USVString repairs lone surrogates before publishing attribute text. */
	error = reflection_scalar(realm, text, &scalar);
	if (error != 0)
		goto cleanup;
	roots[1] = &scalar->cell;

	/* Allocates the known attribute name before changing the real DOM. */
	name = vm_atom_from_ascii(realm->heap, attribute);
	if (name == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* The known name stays live until the actual element owns the attribute. */
	roots[2] = &name->cell;

	/* The ordinary DOM mutation path retains parser, clone and wrapper identity. */
	error = dom_element_set_attribute(element, name, scalar);

cleanup:
	/* No temporary root slot survives either DOM publication or failure. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed conversion or mutation cannot report a completed attribute. */
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: data holds scalar text rather than an expando or serialized rewrite. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Parses the document's fallback base URL: its own URL, or the base a blank or srcdoc document inherited.
 */
static int
reflection_fallback_base(
	struct dom_document *document,
	struct net_url *base)
{
	struct wb_buffer text;
	int error;

	/* Documents without a location host retain their existing about:blank URL. */
	wb_buffer_init(&text);
	error = bind_document_url(document, 1, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}

	/* An absent host URL is about:blank, not the caller's location. */
	if (text.length == 0) {
		error = wb_buffer_append_string(&text, "about:blank");
		if (error != 0) {
			wb_buffer_release(&text);
			return error;
		}
	}

	/* Parses the actual host URL before considering any base element. */
	error = net_url_parse(wb_buffer_string(&text), text.length, NULL, base);
	wb_buffer_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the fallback URL is parsed. */
	return 0;
}

/*
 * Finds the actual document fallback base and first connected HTML base.
 */
int
bind_reflection_base(
	struct dom_document *document,
	struct net_url *base)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct vm_string *attribute;
	struct net_url candidate;
	struct wb_buffer text;
	int refused;
	int forbidden;
	int javascript;
	int data;
	int error;

	error = reflection_fallback_base(document, base);
	if (error != 0)
		return error;

	/* A document that never held an HTML base keeps its own URL, without a walk of the tree. */
	if (document->base_generation == 0)
		return 0;

	/* Only the first HTML base carrying href participates, even if it is invalid: found by a walk of the tree once a generation of the base. */
	if (document->base_element_generation != document->base_generation) {
		document->base_element = NULL;
		for (walk = bind_following(&document->node, &document->node);
		     walk != NULL;
		     walk = bind_following(walk, &document->node)) {
			/* Foreign elements named base cannot change HTML URL resolution. */
			if (walk->type != DOM_ELEMENT)
				continue;

			/* Namespace and canonical tag determine the HTML base element; one without href does not hide later bases. */
			element = (struct dom_element *)walk;
			if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_BASE)
				continue;
			if (dom_attribute_ascii(element, "href") == NULL)
				continue;
			document->base_element = element;
			break;
		}
		document->base_element_generation = document->base_generation;
	}

	/* A tree without a base that has href keeps the fallback URL. */
	element = document->base_element;
	if (element == NULL)
		return 0;
	attribute = dom_attribute_ascii(element, "href");
	if (attribute == NULL)
		return 0;

	/* Encodes the relative base in UTF-8. */
	wb_buffer_init(&text);
	error = vm_string_to_utf8(attribute, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		net_url_release(base);
		return error;
	}

	/* A syntax failure in this first href keeps the document's fallback URL. */
	error = net_url_parse(wb_buffer_string(&text), text.length, base, &candidate);
	if (error == EINVAL) {
		wb_buffer_release(&text);
		return 0;
	}

	/* Memory failure is not a successful fallback. */
	if (error != 0) {
		wb_buffer_release(&text);
		net_url_release(base);
		return error;
	}

	/* Data and javascript URLs cannot replace the HTML document base. */
	javascript = strcmp(candidate.scheme, "javascript");
	data = strcmp(candidate.scheme, "data");
	forbidden = 0;
	if (javascript == 0 || data == 0)
		forbidden = 1;

	/* Nor may a base the window's base-uri refuses; no later base takes its place. */
	refused = 0;
	if (!forbidden) {
		error = reflection_base_policy(document, element, wb_buffer_string(&text), &candidate, &refused);
		if (error != 0) {
			wb_buffer_release(&text);
			net_url_release(&candidate);
			net_url_release(base);
			return error;
		}
	}
	wb_buffer_release(&text);

	/* Transfers the parsed candidate only when its scheme may act as an HTML base (later bases never override the first href in tree order). */
	if (forbidden || refused) {
		net_url_release(&candidate);
	} else {
		net_url_release(base);
		*base = candidate;
	}

	/* Succeeded: the caller owns either its document URL or its first usable base. */
	return 0;
}

/*
 * Keeps what the policies said of the first base element of a document: its
 * href, and the URL of a violation still to be told (NULL: none).  0 or
 * ENOMEM.
 */
static int
reflection_base_record(
	struct dom_document *document,
	const struct dom_element *element,
	const char *href,
	int refused,
	const char *violation)
{
	char *judged;
	char *told;

	/* The copies, before the old ones go. */
	judged = strdup(href);
	told = NULL;
	if (violation != NULL)
		told = strdup(violation);
	if (judged == NULL || (violation != NULL && told == NULL)) {
		free(judged);
		free(told);
		return ENOMEM;
	}

	/* They take the place of the earlier ones. */
	free(document->base_judged);
	free(document->base_violation);
	document->base_judged = judged;
	document->base_judged_element = element;
	document->base_refused = refused;
	document->base_violation = told;
	return 0;
}

/*
 * Asks the base-uri of a document's window whether its first base element
 * may set the base URL to url, once for the element and its href.  It asks
 * quietly, as a layout may be asking; a violation is kept to be told on the
 * page's thread (bind_base_policy_tell).  *refused is 1 when the base URL
 * stays the document's own.  0 or ENOMEM.
 */
static int
reflection_base_policy(
	struct dom_document *document,
	const struct dom_element *element,
	const char *href,
	const struct net_url *url,
	int *refused)
{
	struct bind_window *window;
	struct bind_csp_request request;
	struct wb_buffer text;
	int allowed;
	int violated;
	int differs;
	int error;

	/* A window with no policy takes any base. */
	*refused = 0;
	window = document->view;
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The element and href asked about before keep their answer. */
	differs = 1;
	if (document->base_judged != NULL && document->base_judged_element == element)
		differs = strcmp(document->base_judged, href);
	if (!differs) {
		*refused = document->base_refused;
		return 0;
	}

	/* The policies judge the URL the base would give. */
	wb_buffer_init(&text);
	error = net_url_serialize(url, 0, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_BASE;
	request.url = wb_buffer_string(&text);
	request.quiet = 1;
	violated = 0;
	request.violated = &violated;
	allowed = 0;
	error = bind_csp_check(window, &request, &allowed, NULL);
	if (error == 0) {
		*refused = !allowed;
		error = reflection_base_record(document, element, href, *refused, violated ? wb_buffer_string(&text) : NULL);
	}
	wb_buffer_release(&text);
	return error;
}

/*
 * Judges a window's base element before a <meta> gives the window a policy:
 * a base already in place keeps the answer of the policies it came under,
 * which the new one does not change.  0 or ENOMEM.
 */
int
bind_base_policy_settle(
	struct bind_window *window)
{
	struct dom_document *document;
	struct vm_string *attribute;
	struct wb_buffer href;
	struct net_url url;
	int error;

	/* A document that never held a base has none to settle. */
	document = window->document;
	if (document->base_generation == 0)
		return 0;

	/* Under the policies there are, asking for the base judges it. */
	error = bind_reflection_base(document, &url);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;
	net_url_release(&url);
	if (window->csp_count != 0 || document->base_element == NULL)
		return 0;

	/* Under none, the base in place was let in. */
	attribute = dom_attribute_ascii(document->base_element, "href");
	if (attribute == NULL)
		return 0;
	wb_buffer_init(&href);
	error = vm_string_to_utf8(attribute, &href);
	if (error == 0)
		error = reflection_base_record(document, document->base_element, wb_buffer_string(&href), 0, NULL);
	wb_buffer_release(&href);
	return error;
}

/*
 * Tells a window's page and console of a violation its base element caused,
 * once, on the page's thread; a base nothing has resolved against yet is
 * judged first.  0 or ENOMEM.
 */
int
bind_base_policy_tell(
	struct bind_window *window)
{
	struct bind_csp_request request;
	struct dom_document *document;
	struct net_url url;
	char *told;
	int allowed;
	int error;

	/* Only a live window under a policy, whose document holds or held a base. */
	if (window == NULL || window->detached || window->csp_count == 0 || window->document == NULL || window->document->base_generation == 0)
		return 0;
	document = window->document;
	error = bind_reflection_base(document, &url);
	if (error == ENOMEM)
		return ENOMEM;
	if (error == 0)
		net_url_release(&url);
	if (document->base_violation == NULL)
		return 0;

	/* The violation is told where the event can be queued. */
	told = document->base_violation;
	document->base_violation = NULL;
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_BASE;
	request.url = told;
	allowed = 0;
	error = bind_csp_check(window, &request, &allowed, NULL);
	free(told);
	return error;
}

/* Reports the form an exact tagged element's form attribute names, or null (form). */
static int
reflection_form_owner(
	struct vm_realm *realm,
	vm_value this_value,
	int tag,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_element *owner;
	int error;

	/* Requires the interface's actual HTML element even when the getter is borrowed. */
	error = reflection_this(realm, this_value, tag, &element);
	if (error != 0)
		return error;

	/* No owner is null. */
	owner = dom_form_reported_owner(element);
	if (owner == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the owner's wrapper. */
	return bind_wrap(NULL, &owner->node, result);
}

/* The read-only form owner getters, one brand each. */
#define FORM_OWNER(function, tag) \
	int bind_##function##_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return reflection_form_owner(realm, this_value, tag, result); \
	}

FORM_OWNER(button, DOM_TAG_BUTTON)
FORM_OWNER(fieldset, DOM_TAG_FIELDSET)
FORM_OWNER(label, DOM_TAG_LABEL)
FORM_OWNER(legend, DOM_TAG_LEGEND)
FORM_OWNER(object, DOM_TAG_OBJECT)
FORM_OWNER(option, DOM_TAG_OPTION)
FORM_OWNER(output, DOM_TAG_OUTPUT)
FORM_OWNER(select, DOM_TAG_SELECT)
FORM_OWNER(textarea, DOM_TAG_TEXTAREA)

/* Replaces an output's children with one text node of the units (the replace-all of its value setters and reset). */
static int
output_replace(
	struct vm_realm *realm,
	struct dom_element *element,
	const uint16_t *units,
	size_t length)
{
	int status;

	/* The frames in the children are unloaded before they go, as for textContent. */
	status = bind_frames_unload(&element->node, 0);
	if (status != 0)
		return status;
	return bind_replace_all_text(realm, &element->node, units, length);
}

/* Reports an output's default value: the one a script's setting of its value saved, else its text (defaultValue). */
int
bind_output_default_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = reflection_this(realm, this_value, DOM_TAG_OUTPUT, &element);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (element->output_default != NULL) {
		*result = vm_value_cell(&element->output_default->cell);
		return vm_pin_return(realm->heap, mark, 0);
	}
	status = vm_native_run(realm, bind_output_value_get, this_value, args, count, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Sets an output's default value: its text while it has no saved one, else the saved one (defaultValue). */
int
bind_output_default_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *string;
	struct wb_units units;
	int status;

	/* The output and the new value, converted as a DOMString. */
	*result = VM_VALUE_UNDEFINED;
	status = reflection_this(realm, this_value, DOM_TAG_OUTPUT, &element);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;

	/* A saved default value takes it, the text being the value. */
	if (element->output_default != NULL) {
		element->output_default = string;
		dom_node_barrier(&element->node, string);
		return 0;
	}

	/* Else the text, which is both the value and the default value. */
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status == 0)
		status = output_replace(realm, element, units.data, units.length);
	wb_units_release(&units);
	return status;
}

/* Reports an output's value: its descendants' text (value). */
int
bind_output_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = reflection_this(realm, this_value, DOM_TAG_OUTPUT, &element);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = bind_text_content(&element->node, &units);
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	return status;
}

/* Sets an output's value: the text it had is saved as its default value first, unless one is saved already (value). */
int
bind_output_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *string;
	struct wb_units units;
	struct wb_units text;
	int status;

	/* The output and the new value, converted as a DOMString (the conversion may run script). */
	*result = VM_VALUE_UNDEFINED;
	status = reflection_this(realm, this_value, DOM_TAG_OUTPUT, &element);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The text it has now becomes its default value, when it has none saved. */
	if (element->output_default == NULL) {
		wb_units_init(&text);
		status = bind_text_content(&element->node, &text);
		if (status == 0) {
			string = vm_string_from_units(element->node.document->heap, text.data, text.length);
			if (string == NULL)
				status = ENOMEM;
		}
		wb_units_release(&text);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
		element->output_default = string;
		dom_node_barrier(&element->node, string);
	}

	/* The new value replaces its children. */
	status = output_replace(realm, element, units.data, units.length);
	wb_units_release(&units);
	return status;
}

/* Reports an output's type, which is always "output" (type). */
int
bind_output_type_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = reflection_this(realm, this_value, DOM_TAG_OUTPUT, &element);
	if (status != 0)
		return status;
	return bind_string(realm, "output", result);
}

/*
 * Puts each output a form owns back to its default (the outputs' part of the form's reset): its default value replaces
 * its children, and it has no saved default value from then on.  The outputs are taken in tree order.
 */
int
bind_form_reset_outputs(
	struct vm_realm *realm,
	struct dom_element *form)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *element;
	struct wb_units units;
	int status;

	root = dom_tree_root(&form->node);
	for (node = root; node != NULL; node = bind_following(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_OUTPUT || dom_form_owner(element) != form)
			continue;

		/* The default value: the saved one, else the text it has. */
		wb_units_init(&units);
		if (element->output_default != NULL)
			status = vm_string_append_units(element->output_default, &units);
		else
			status = bind_text_content(&element->node, &units);
		if (status == 0)
			status = output_replace(realm, element, units.data, units.length);
		wb_units_release(&units);
		if (status != 0)
			return status;
		element->output_default = NULL;
	}

	/* Succeeded: the form's outputs have their defaults. */
	return 0;
}

/*
 * Reads a branded element's raw content attribute, with absence yielding
 * empty text.
 */
int
bind_reflection_get(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	int error;

	/* Brands the actual node before reading an attribute or invoking script conversion. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;

	/* Existing strings already belong to the traced DOM attribute collection. */
	attribute = dom_attribute_ascii(element, name);
	if (attribute != NULL) {
		*result = vm_value_cell(attribute);
		return 0;
	}

	/* An absent ordinary reflected DOMString is the empty string. */
	error = bind_string(realm, "", result);
	if (error != 0)
		return error;

	/* Succeeded: an absent attribute is represented without creating one. */
	return 0;
}

/* Reflects one [LegacyNullToEmptyString] DOMString setter through existing DOM mutation storage. */
static int
reflection_set_null_empty(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	const vm_value *args,
	unsigned count)
{
	struct dom_element *element;
	vm_value value;
	size_t mark;
	int error;

	/* Rejects a foreign receiver before evaluating the setter argument. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;

	/* Null converts to the empty string per Web IDL [LegacyNullToEmptyString]. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	value = js_argument(args, count, 0);
	if (value == VM_VALUE_NULL) {
		error = bind_string(realm, "", &value);
		if (error != 0) {
			vm_pin_leave(realm->heap, mark);
			return error;
		}
	}

	/* Converts the argument once and writes it. */
	error = bind_reflection_write(realm, element, name, value);
	vm_pin_leave(realm->heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: both script and content-attribute views see the same value. */
	return 0;
}

/*
 * Reflects one DOMString setter through existing DOM mutation storage.
 */
int
bind_reflection_set(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	const vm_value *args,
	unsigned count)
{
	struct dom_element *element;
	int error;

	/* Rejects a foreign receiver before evaluating the setter argument. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;

	/* Converts the argument once and writes it. */
	error = bind_reflection_write(realm, element, name, js_argument(args, count, 0));
	if (error != 0)
		return error;

	/* Succeeded: both script and content-attribute views see the same value. */
	return 0;
}

/*
 * Converts a value to a DOMString and writes it to a content attribute of an
 * element the caller has already branded.
 */
int
bind_reflection_write(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *name,
	vm_value value)
{
	struct vm_string *attribute;
	struct vm_string *text;
	struct vm_cell *roots[2];
	unsigned index;
	unsigned registered;
	int error;

	/* Allocates the constant attribute atom before the one potentially reentrant conversion. */
	attribute = vm_atom_from_ascii(realm->heap, name);
	if (attribute == NULL)
		return ENOMEM;

	/* A user conversion may collect before either string enters the DOM. */
	roots[0] = &attribute->cell;
	roots[1] = NULL;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		error = vm_heap_add_root(realm->heap, &roots[index]);
		if (error != 0)
			goto cleanup;

		/* Cleanup removes only the slots acquired by this setter. */
		registered++;
	}

	/* Converts once; Symbol or user conversion exceptions leave the attribute untouched. */
	error = bind_to_string(realm, value, &text);
	if (error != 0)
		goto cleanup;
	roots[1] = &text->cell;

	/* Mutates the real DOM and its ordinary generation, preserving exact UTF-16 text. */
	error = dom_element_set_attribute(element, attribute, text);

cleanup:
	/* Published attributes are now owned by the actual DOM element. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed string conversion or native mutation reports its exact error. */
	if (error != 0)
		return error;

	/* Succeeded: the content attribute holds the converted text. */
	return 0;
}

/*
 * Compares an attribute with one canonical ASCII keyword without allocating
 * text.  An absent attribute matches none.
 */
int
bind_reflection_equal_folded(
	const struct vm_string *text,
	const char *keyword)
{
	size_t length;
	size_t index;
	uint16_t unit;

	/* Absence cannot name an explicit enumerated state. */
	if (text == NULL)
		return 0;

	/* Enumerated keywords match exactly, without trimming attribute whitespace. */
	length = strlen(keyword);
	if (text->length != length)
		return 0;

	/* Folds only ASCII uppercase units while comparing the canonical keyword. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(text, index);
		if (unit >= 'A' && unit <= 'Z')
			unit += 'a' - 'A';

		/* A mismatched unit prevents this keyword from selecting its state. */
		if (unit != (uint16_t)(unsigned char)keyword[index])
			return 0;
	}

	/* Succeeded: the attribute names this exact enumerated keyword. */
	return 1;
}

/*
 * Reports whether a branded element carries a content attribute (a reflected
 * boolean).
 */
int
bind_reflection_bool_get(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	vm_value *result)
{
	struct dom_element *element;
	int error;

	/* Brands the actual node before reading its attribute. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;

	/* Presence alone is true, whatever the attribute's text. */
	*result = vm_value_boolean(dom_attribute_ascii(element, name) != NULL);

	/* Succeeded: the boolean follows the content attribute. */
	return 0;
}

/*
 * Adds the empty content attribute for a true value and removes it for a
 * false one.
 */
int
bind_reflection_bool_set(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	const vm_value *args,
	unsigned count)
{
	struct dom_element *element;
	int truth;
	int error;

	/* Brands before the conversion, which runs no user code. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;

	/* True stores the canonical empty value; false removes the attribute. */
	truth = vm_to_boolean(js_argument(args, count, 0));
	if (truth)
		error = bind_reflection_store(realm, element, name, "");
	else
		error = bind_reflection_store(realm, element, name, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the attribute's presence is the value. */
	return 0;
}

/*
 * Reports an unsigned long attribute: the fallback when it is absent, does
 * not parse or is past the signed limit.
 */
int
bind_reflection_ulong_get(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	uint32_t fallback,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	uint32_t number;
	int parsed;
	int error;

	/* Brands the actual node before reading its attribute. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;

	/* An absent or invalid value takes the default. */
	number = fallback;
	attribute = dom_attribute_ascii(element, name);
	if (attribute != NULL) {
		parsed = reflection_parse_ulong(attribute, &number);
		if (!parsed)
			number = fallback;
	}

	/* Succeeded: the parsed number. */
	*result = vm_value_int32((int32_t)number);
	return 0;
}

/*
 * Stores an unsigned long after its WebIDL conversion; a value past the
 * signed limit stores the fallback.
 */
int
bind_reflection_ulong_set(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	uint32_t fallback,
	const vm_value *args,
	unsigned count)
{
	struct dom_element *element;
	char digits[16];
	uint32_t number;
	unsigned position;
	int error;

	/* Brands before the conversion, which may run user code. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;
	error = vm_to_uint32(realm, js_argument(args, count, 0), &number);
	if (error != 0)
		return error;

	/* A value past the signed limit cannot be read back, so the default is stored. */
	if (number > 2147483647U)
		number = fallback;

	/* Writes the decimal digits from the end of the buffer. */
	position = sizeof(digits) - 1U;
	digits[position] = '\0';
	do {
		position--;
		digits[position] = (char)('0' + (number % 10U));
		number /= 10U;
	} while (number != 0U);

	/* Stores the digits as the attribute's text. */
	error = bind_reflection_store(realm, element, name, &digits[position]);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the digits. */
	return 0;
}

/*
 * Stores constant ASCII text in a content attribute of an element the caller
 * has already branded, or removes the attribute when there is no text.
 */
int
bind_reflection_store(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *name,
	const char *text)
{
	struct vm_string *attribute;
	struct vm_string *value;
	struct vm_cell *roots[2];
	unsigned index;
	unsigned registered;
	int error;

	/* Allocates the attribute atom before changing the DOM. */
	attribute = vm_atom_from_ascii(realm->heap, name);
	if (attribute == NULL)
		return ENOMEM;

	/* The atom and the value stay live until the element owns them. */
	roots[0] = &attribute->cell;
	roots[1] = NULL;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		error = vm_heap_add_root(realm->heap, &roots[index]);
		if (error != 0)
			goto cleanup;

		/* Cleanup owns only the slots acquired here. */
		registered++;
	}

	/* No text removes the attribute through the ordinary DOM mutation path. */
	if (text == NULL) {
		error = dom_element_remove_attribute(element, attribute);
		goto cleanup;
	}

	/* The text becomes the attribute through the ordinary DOM mutation path. */
	value = vm_atom_from_ascii(realm->heap, text);
	if (value == NULL) {
		error = ENOMEM;
		goto cleanup;
	}
	roots[1] = &value->cell;
	error = dom_element_set_attribute(element, attribute, value);

cleanup:
	/* No temporary root slot survives either mutation or failure. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed allocation or mutation reports its exact error. */
	if (error != 0)
		return error;

	/* Succeeded: the attribute follows the stored text. */
	return 0;
}

/*
 * Reads a signed integer as HTML's rules do: leading ASCII whitespace, one
 * sign and a run of digits, the rest ignored.  Gives the sign and the
 * magnitude, which saturates at 2147483649 (past every range a reader
 * allows).  1 when there is at least one digit, else 0.
 */
int
bind_reflection_parse_integer(
	const struct vm_string *text,
	int *negative,
	uint32_t *magnitude)
{
	size_t index;
	size_t length;
	uint16_t unit;
	uint32_t value;
	uint32_t next;
	int digits;

	/* Leading ASCII whitespace is skipped. */
	length = text->length;
	index = 0;
	while (index < length) {
		unit = vm_string_at(text, index);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\f' && unit != '\r')
			break;
		index++;
	}

	/* An optional sign precedes the digits. */
	*negative = 0;
	if (index < length) {
		unit = vm_string_at(text, index);
		if (unit == '-') {
			*negative = 1;
			index++;
		} else if (unit == '+') {
			index++;
		}
	}

	/* The digits end at the first other unit; past the limit the magnitude stays at it. */
	value = 0;
	digits = 0;
	while (index < length) {
		unit = vm_string_at(text, index);
		if (unit < '0' || unit > '9')
			break;
		next = (uint32_t)(unit - '0');
		if (value > (2147483649U - next) / 10U)
			value = 2147483649U;
		else
			value = value * 10U + next;
		digits++;
		index++;
	}

	/* No digit is no number. */
	if (digits == 0)
		return 0;

	/* Succeeded: the sign and the magnitude. */
	*magnitude = value;
	return 1;
}

/* Reports a label's labeled control, or null (control). */
static int
label_control_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_element *control;
	int error;

	/* Requires an actual HTML label even when the getter is borrowed. */
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	error = reflection_this(realm, this_value, DOM_TAG_LABEL, &element);
	if (error != 0)
		return error;

	/* No labeled control is null. */
	control = dom_label_control(element);
	if (control == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the control's wrapper. */
	return bind_wrap(NULL, &control->node, result);
}

/* Reports canonical button type, including the context-dependent Auto state. */
static int
button_type_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_node *parent;
	struct vm_string *attribute;
	const char *type;
	int matches;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Requires an actual HTML button even when the getter is borrowed. */
	error = reflection_this(realm, this_value, DOM_TAG_BUTTON, &element);
	if (error != 0)
		return error;

	/* Missing or unrecognized type begins in the Auto state. */
	attribute = dom_attribute_ascii(element, "type");
	type = NULL;
	matches = bind_reflection_equal_folded(attribute, "submit");
	if (matches) {
		type = "submit";
	} else {
		/* An explicit reset keyword names the Reset Button state. */
		matches = bind_reflection_equal_folded(attribute, "reset");
		if (matches) {
			type = "reset";
		} else {
			/* An explicit button keyword names the inert Button state. */
			matches = bind_reflection_equal_folded(attribute, "button");
			if (matches)
				type = "button";
		}
	}

	/* Auto buttons normally submit unless command targeting or select context applies. */
	if (type == NULL) {
		type = "submit";
		attribute = dom_attribute_ascii(element, "command");
		if (attribute != NULL)
			type = "button";

		/* A command target also prevents the Auto state from being a submit button. */
		attribute = dom_attribute_ascii(element, "commandfor");
		if (attribute != NULL)
			type = "button";

		/* Any direct HTML select parent makes Auto report button. */
		parent = element->node.parent;
		if (parent != NULL && parent->type == DOM_ELEMENT) {
			if (((struct dom_element *)parent)->ns == DOM_NS_HTML &&
			    ((struct dom_element *)parent)->tag == DOM_TAG_SELECT)
				type = "button";
		}
	}

	/* Publishes the canonical type without changing the raw content attribute. */
	error = bind_string(realm, type, result);
	if (error != 0)
		return error;

	/* Succeeded: the caller sees the button's current canonical type. */
	return 0;
}

/* Sets the raw type attribute after DOMString conversion. */
static int
button_type_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Setters have undefined completion while reflecting through the actual DOM. */
	*result = VM_VALUE_UNDEFINED;

	/* Uses ordinary DOM attribute storage rather than a wrapper expando. */
	error = bind_reflection_set(realm, this_value, DOM_TAG_BUTTON, "type", args, count);
	if (error != 0)
		return error;

	/* Succeeded: the reflected attribute follows the branded DOM element. */
	return 0;
}

/* Reports the raw value attribute on the branded HTML receiver. */
static int
button_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Uses ordinary DOM attribute storage rather than a wrapper expando. */
	error = bind_reflection_get(realm, this_value, DOM_TAG_BUTTON, "value", result);
	if (error != 0)
		return error;

	/* Succeeded: the reflected attribute follows the branded DOM element. */
	return 0;
}

/* Sets the raw value attribute after DOMString conversion. */
static int
button_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Setters have undefined completion while reflecting through the actual DOM. */
	*result = VM_VALUE_UNDEFINED;

	/* Uses ordinary DOM attribute storage rather than a wrapper expando. */
	error = bind_reflection_set(realm, this_value, DOM_TAG_BUTTON, "value", args, count);
	if (error != 0)
		return error;

	/* Succeeded: the reflected attribute follows the branded DOM element. */
	return 0;
}

/* Reports the raw for attribute on the branded HTML receiver. */
static int
label_for_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Uses ordinary DOM attribute storage rather than a wrapper expando. */
	error = bind_reflection_get(realm, this_value, DOM_TAG_LABEL, "for", result);
	if (error != 0)
		return error;

	/* Succeeded: the reflected attribute follows the branded DOM element. */
	return 0;
}

/* Sets the raw for attribute after DOMString conversion. */
static int
label_for_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Setters have undefined completion while reflecting through the actual DOM. */
	*result = VM_VALUE_UNDEFINED;

	/* Uses ordinary DOM attribute storage rather than a wrapper expando. */
	error = bind_reflection_set(realm, this_value, DOM_TAG_LABEL, "for", args, count);
	if (error != 0)
		return error;

	/* Succeeded: the reflected attribute follows the branded DOM element. */
	return 0;
}

/* Reports the raw http-equiv attribute on the branded HTML receiver. */
static int
meta_http_equiv_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Uses ordinary DOM attribute storage rather than a wrapper expando. */
	error = bind_reflection_get(realm, this_value, DOM_TAG_META, "http-equiv", result);
	if (error != 0)
		return error;

	/* Succeeded: the reflected attribute follows the branded DOM element. */
	return 0;
}

/* Sets the raw http-equiv attribute after DOMString conversion. */
static int
meta_http_equiv_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Setters have undefined completion while reflecting through the actual DOM. */
	*result = VM_VALUE_UNDEFINED;

	/* Uses ordinary DOM attribute storage rather than a wrapper expando. */
	error = bind_reflection_set(realm, this_value, DOM_TAG_META, "http-equiv", args, count);
	if (error != 0)
		return error;

	/* Succeeded: the reflected attribute follows the branded DOM element. */
	return 0;
}

/* Resolves object data through the shared native URL attribute path. */
static int
object_data_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The helper brands an actual object before accessing its data attribute. */
	error = bind_reflect_url_get(realm, this_value, DOM_TAG_OBJECT, "data", result);
	if (error != 0)
		return error;

	/* Succeeded: data reflects the actual owning Document URL. */
	return 0;
}

/* Reflects object data through the shared scalar conversion path. */
static int
object_data_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The helper brands before potentially reentrant conversion. */
	error = bind_reflect_url_set(realm, this_value, DOM_TAG_OBJECT, "data", args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: data owns the converted scalar attribute text. */
	return 0;
}

/* Releases URL getter temporaries on every checked error or successful completion. */
static void
reflection_url_release(
	struct net_url *base,
	struct net_url *parsed,
	struct wb_buffer *raw,
	struct wb_buffer *serialized)
{
	/* URL parser outputs are zero initialized even when syntax or allocation fails. */
	net_url_release(parsed);
	net_url_release(base);
	wb_buffer_release(serialized);
	wb_buffer_release(raw);

	/* Succeeded: no temporary URL records or encoded text remain owned by the getter. */
	return;
}

/* Copies scalar text by replacing lone surrogates through the existing UTF-8 codec. */
static int
reflection_scalar(
	struct vm_realm *realm,
	struct vm_string *text,
	struct vm_string **scalar)
{
	struct wb_buffer bytes;
	int error;

	/* Encodes complete code points, replacing lone UTF-16 surrogates. */
	wb_buffer_init(&bytes);
	error = vm_string_to_utf8(text, &bytes);
	if (error != 0) {
		wb_buffer_release(&bytes);
		return error;
	}

	/* The new fixed string owns its characters before the temporary bytes are released. */
	*scalar = vm_string_fixed_utf8(realm->heap, wb_buffer_string(&bytes), bytes.length);
	wb_buffer_release(&bytes);
	if (*scalar == NULL)
		return ENOMEM;

	/* Succeeded: the string contains scalar values only. */
	return 0;
}

/* Rejects receivers whose actual node is not the required HTML element kind. */
static int
reflection_this(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	struct dom_element **element)
{
	struct dom_node *node;
	int error;

	/* Checks internal DOM identity rather than prototypes or script properties. */
	*element = NULL;
	node = bind_node_of(receiver);
	if (node == NULL || node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* A host that failed to publish the exception still cannot admit this receiver. */
		return EINVAL;
	}

	/* The HTML namespace and exact tag define this interface's receiver brand. */
	*element = (struct dom_element *)node;
	if ((*element)->ns != DOM_NS_HTML || (*element)->tag != tag) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* A host that failed to publish the exception still cannot admit this receiver. */
		return EINVAL;
	}

	/* Succeeded: the caller may read or update this element's content attributes. */
	return 0;
}

/* Reports a limited-to-known-keywords attribute: the keyword it matches, else the first keyword. */
static int
reflection_enum_get(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	const char *name,
	const char *const *keywords,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	unsigned index;
	int error;

	/* Brands the actual node before reading its attribute. */
	error = reflection_this(realm, receiver, tag, &element);
	if (error != 0)
		return error;

	/* A list that starts with the empty keyword has it for a missing attribute only: the default of an unknown value is the next one. */
	attribute = dom_attribute_ascii(element, name);
	if (attribute != NULL && keywords[0][0] == '\0')
		keywords++;

	/* A missing or unknown value keeps the default, the first keyword. */
	for (index = 0; keywords[index] != NULL; index++) {
		if (bind_reflection_equal_folded(attribute, keywords[index]))
			break;
	}
	if (keywords[index] == NULL)
		index = 0;

	/* Publishes the canonical keyword without changing the content attribute. */
	error = bind_string(realm, keywords[index], result);
	if (error != 0)
		return error;

	/* Succeeded: the keyword names the attribute's state. */
	return 0;
}

/* Parses a non-negative integer, accepting only the range of a signed 32-bit value. */
static int
reflection_parse_ulong(
	const struct vm_string *text,
	uint32_t *number)
{
	uint32_t value;
	int negative;
	int parsed;

	/* Reads the sign and the digits. */
	parsed = bind_reflection_parse_integer(text, &negative, &value);
	if (!parsed)
		return 0;

	/* A number past the signed limit is an error, and so is a negative number other than zero. */
	if (value > 2147483647U)
		return 0;
	if (negative && value != 0U)
		return 0;

	/* Succeeded: the number is in range. */
	*number = value;
	return 1;
}
