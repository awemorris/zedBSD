/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Trusted Types: the values (TrustedHTML, TrustedScript and
 * TrustedScriptURL), the window's trustedTypes, the table of which element's
 * attributes and properties take which of them, the judgement of a value given
 * to a sink, the native the prelude's own sinks are judged with, and the
 * natives of the script group "trusted-types"
 * (bind/surface-js/trusted-types.js), which holds the policy factory and the
 * policies.
 *
 * A value is a platform object with a cell of its own that keeps its kind and
 * its string, so the engine can tell a value it made from an object that only
 * has the interface's prototype, and read its string without running anything
 * of the page's.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "js/builtin.h"
#include "vm/core.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The longest element, attribute or namespace name the table is asked about, with its end; a longer one matches nothing. */
#define TRUSTED_NAME_SIZE 64U

/* The namespaces the table tells apart: HTML (and none given), SVG, XLink, none, MathML (of an element only), and any other. */
enum trusted_namespace {
	TRUSTED_NAMESPACE_HTML,
	TRUSTED_NAMESPACE_SVG,
	TRUSTED_NAMESPACE_XLINK,
	TRUSTED_NAMESPACE_NONE,
	TRUSTED_NAMESPACE_MATHML,
	TRUSTED_NAMESPACE_OTHER
};

/*
 * One attribute or property that takes a trusted value: the element's local
 * name and namespace, the member's name, whether it is a property, and the
 * kind of value.  The event handler attributes and the properties of every
 * element are kept apart, below.
 */
struct trusted_sink {
	const char *element;
	const char *name;
	int element_namespace;
	int property;
	int kind;
};

/*
 * The state of one trusted value: its kind and its string.  It lives as long
 * as the object that keeps it.
 */
struct trusted_value {
	struct vm_cell cell;
	int kind;
	vm_value string;
};

/* The two sinks of a string that is made into code; eval words their refusal itself, so they have no message. */
static const struct bind_trusted_sink trusted_eval_sink = {
	BIND_TRUSTED_SCRIPT, "", "eval", 0
};
static const struct bind_trusted_sink trusted_function_sink = {
	BIND_TRUSTED_SCRIPT, "", "Function", 0
};

/* The sinks of the text a script element is about to run, whose refusal is only reported, so they have no message. */
static const struct bind_trusted_sink trusted_script_sink = {
	BIND_TRUSTED_SCRIPT, "", "HTMLScriptElement text", 0
};
static const struct bind_trusted_sink trusted_svg_script_sink = {
	BIND_TRUSTED_SCRIPT, "", "SVGScriptElement text", 0
};

/* The sink of a javascript: URL's script, whose refusal is only reported, so it has no message. */
static const struct bind_trusted_sink trusted_url_sink = {
	BIND_TRUSTED_SCRIPT, "", "Location href", 0
};

/* The sinks the prelude judges, which it names. */
static const struct bind_trusted_sink trusted_named_sinks[] = {
	{ BIND_TRUSTED_HTML, "Failed to execute 'parseFromString' on 'DOMParser'", "DOMParser parseFromString", 0 },
	{ BIND_TRUSTED_HTML, "Failed to execute 'parseHTMLUnsafe' on 'Document'", "Document parseHTMLUnsafe", 0 },
	{ BIND_TRUSTED_HTML, "Failed to execute 'execCommand' on 'Document'", "Document execCommand", 0 },
	{ BIND_TRUSTED_SCRIPT_URL, "Failed to construct 'Worker'", "Worker constructor", 0 },
	{ BIND_TRUSTED_SCRIPT_URL, "Failed to execute 'importScripts' on 'WorkerGlobalScope'", "WorkerGlobalScope importScripts", 0 }
};

/* The properties of an element that take a trusted value, by the name they are asked for (an attribute's, or the property's own), and their sinks.  Constant for the life of the program. */
static const struct trusted_reflection {
	int tag;
	const char *attribute;
	struct bind_trusted_sink sink;
} trusted_reflections[] = {
	{ DOM_TAG_IFRAME, "srcdoc", { BIND_TRUSTED_HTML, "Failed to set the 'srcdoc' property on 'HTMLIFrameElement'", "HTMLIFrameElement srcdoc", 0 } },
	{ DOM_TAG_SCRIPT, "src", { BIND_TRUSTED_SCRIPT_URL, "Failed to set the 'src' property on 'HTMLScriptElement'", "HTMLScriptElement src", 0 } },
	{ DOM_TAG_EMBED, "src", { BIND_TRUSTED_SCRIPT_URL, "Failed to set the 'src' property on 'HTMLEmbedElement'", "HTMLEmbedElement src", 0 } },
	{ DOM_TAG_OBJECT, "data", { BIND_TRUSTED_SCRIPT_URL, "Failed to set the 'data' property on 'HTMLObjectElement'", "HTMLObjectElement data", 0 } },
	{ DOM_TAG_OBJECT, "codebase", { BIND_TRUSTED_SCRIPT_URL, "Failed to set the 'codeBase' property on 'HTMLObjectElement'", "HTMLObjectElement codeBase", 0 } },
	{ DOM_TAG_SCRIPT, "text", { BIND_TRUSTED_SCRIPT, "Failed to set the 'text' property on 'HTMLScriptElement'", "HTMLScriptElement text", 0 } },
	{ DOM_TAG_SCRIPT, "textContent", { BIND_TRUSTED_SCRIPT, "Failed to set the 'textContent' property on 'HTMLScriptElement'", "HTMLScriptElement textContent", 1 } },
	{ DOM_TAG_SCRIPT, "innerText", { BIND_TRUSTED_SCRIPT, "Failed to set the 'innerText' property on 'HTMLScriptElement'", "HTMLScriptElement innerText", 1 } }
};

static int trusted_dom_namespace(int ns);
static int trusted_type_of(const char *element, const char *name, int element_namespace, int attribute_namespace, int property);
static int trusted_judge(struct vm_realm *realm, struct dom_document *document, const struct bind_trusted_sink *sink, vm_value *value);
static int trusted_keep_script(struct vm_realm *realm, struct dom_element *script, vm_value text);
static int trusted_ask_default(struct vm_realm *realm, struct bind_window *window, const struct bind_trusted_sink *sink, const vm_value *text, vm_value *returned);
static size_t trusted_after_anonymous(const struct vm_string *source);
static int trusted_violation(struct dom_document *document, const struct bind_trusted_sink *sink, vm_value returned, const vm_value *text, size_t skip, int *allowed, struct wb_buffer *requirement);
static int trusted_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int trusted_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int trusted_attribute_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int trusted_property_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int trusted_type_mapping(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int trusted_allow_policy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int trusted_set_default(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int trusted_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static const char *trusted_kind_name(int kind);
static int trusted_ascii(vm_value value, char *buffer, size_t size);
static int trusted_namespace_of(vm_value value, int unset);
static int trusted_is_handler(const char *name);
static int trusted_element_mapping(struct vm_realm *realm, const char *element, const vm_value *mapping);
static int trusted_side_mapping(struct vm_realm *realm, const char *element, int property, const vm_value *side);
static int trusted_every_mapping(struct vm_realm *realm, const vm_value *mapping);
static int trusted_put(struct vm_realm *realm, const vm_value *object, const char *name, vm_value value);
static int trusted_put_name(struct vm_realm *realm, const vm_value *object, const char *name, int kind);
static int trusted_new_object(struct vm_realm *realm, vm_value *object);
static void trusted_value_visit(struct vm_visitor *visitor, struct vm_cell *cell);

/* The cell of a trusted value; C code keeps it by its address. */
static const struct vm_cell_type trusted_value_type = { "trusted-value", trusted_value_visit, NULL, VM_CELL_FIXED };

/* The natives the script's host has besides the common ones.  Constant for the life of the program. */
const struct bind_group_native bind_trusted_natives[] = {
	{ "make", 2, trusted_make },
	{ "text", 2, trusted_text },
	{ "attributeType", 4, trusted_attribute_type },
	{ "propertyType", 3, trusted_property_type },
	{ "typeMapping", 0, trusted_type_mapping },
	{ "allowPolicy", 2, trusted_allow_policy },
	{ "setDefault", 1, trusted_set_default },
	{ NULL, 0, NULL }
};

/*
 * The attributes and properties of single elements that take a trusted value,
 * in the order getTypeMapping lists them: one element after another, its
 * attributes before its properties.  Constant for the life of the program.
 */
static const struct trusted_sink trusted_sinks[] = {
	{ "embed", "src", TRUSTED_NAMESPACE_HTML, 0, BIND_TRUSTED_SCRIPT_URL },
	{ "embed", "src", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_SCRIPT_URL },
	{ "iframe", "srcdoc", TRUSTED_NAMESPACE_HTML, 0, BIND_TRUSTED_HTML },
	{ "iframe", "srcdoc", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_HTML },
	{ "object", "codebase", TRUSTED_NAMESPACE_HTML, 0, BIND_TRUSTED_SCRIPT_URL },
	{ "object", "data", TRUSTED_NAMESPACE_HTML, 0, BIND_TRUSTED_SCRIPT_URL },
	{ "object", "codeBase", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_SCRIPT_URL },
	{ "object", "data", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_SCRIPT_URL },
	{ "script", "src", TRUSTED_NAMESPACE_HTML, 0, BIND_TRUSTED_SCRIPT_URL },
	{ "script", "href", TRUSTED_NAMESPACE_SVG, 0, BIND_TRUSTED_SCRIPT_URL },
	{ "script", "innerText", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_SCRIPT },
	{ "script", "src", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_SCRIPT_URL },
	{ "script", "text", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_SCRIPT },
	{ "script", "textContent", TRUSTED_NAMESPACE_HTML, 1, BIND_TRUSTED_SCRIPT },
	{ "script", "href", TRUSTED_NAMESPACE_SVG, 1, BIND_TRUSTED_SCRIPT_URL }
};

/* The elements of trusted_sinks, in the order getTypeMapping lists them.  Constant for the life of the program. */
static const char *const trusted_elements[] = { "embed", "iframe", "object", "script" };

/*
 * The event handler attributes, which take a TrustedScript on every element,
 * in the order getTypeMapping lists them.  Constant for the life of the
 * program.
 */
static const char *const trusted_handlers[] = {
	"onabort", "onabortpayment", "onactivate", "onactive", "onaddsourcebuffer", "onaddstream", "onaddtrack",
	"onadvertisementreceived", "onafterprint", "onanimationcancel", "onanimationend", "onanimationiteration",
	"onanimationstart", "onappinstalled", "onaudioend", "onaudioprocess", "onaudiostart", "onautofill", "onauxclick",
	"onbackgroundfetchabort", "onbackgroundfetchclick", "onbackgroundfetchfail", "onbackgroundfetchsuccess",
	"onbeforecopy", "onbeforecreatepolicy", "onbeforecut", "onbeforefilter", "onbeforeinput", "onbeforeinstallprompt",
	"onbeforematch", "onbeforepaste", "onbeforeprint", "onbeforetoggle", "onbeforeunload", "onbeforexrselect",
	"onbegin", "onbeginevent", "onbitrateinfochange", "onblocked", "onblur", "onboundary", "onbufferedamountlow",
	"oncancel", "oncanmakepayment", "oncanplay", "oncanplaythrough", "oncapturedmousechange", "oncapturehandlechange",
	"onchange", "oncharacterboundsupdate", "oncharacteristicvaluechanged", "onchargingchange", "onchargingtimechange",
	"onchecked", "onclick", "onclipboardchange", "onclose", "onclosing", "oncommand", "oncomplete", "oncompositionend",
	"oncompositionstart", "oncompositionupdate", "onconfigurationchange", "onconnect", "onconnecting",
	"onconnectionavailable", "onconnectionstatechange", "oncontentdelete", "oncontentvisibilityautostatechange",
	"oncontextlost", "oncontextmenu", "oncontextoverflow", "oncontextrestored", "oncontrollerchange", "oncookiechange",
	"oncopy", "oncuechange", "oncurrententrychange", "oncurrentscreenchange", "oncut", "ondataavailable",
	"ondatachannel", "ondblclick", "ondequeue", "ondevicechange", "ondevicemotion", "ondeviceorientation",
	"ondeviceorientationabsolute", "ondischargingtimechange", "ondisconnect", "ondispose", "ondomactivate",
	"ondomcontentloaded", "ondomfocusin", "ondomfocusout", "ondownloadprogress", "ondrag", "ondragend", "ondragenter",
	"ondragleave", "ondragover", "ondragstart", "ondrop", "ondurationchange", "onelementgeometryupdate", "onemptied",
	"onencrypted", "onend", "onended", "onendevent", "onenter", "onenterpictureinpicture", "onerror", "onexit",
	"onfetch", "onfinish", "onfocus", "onfocusin", "onfocusout", "onformdata", "onframeratechange", "onfreeze",
	"onfullscreenchange", "onfullscreenerror", "ongamepadconnected", "ongamepaddisconnected",
	"ongamepadrawinputchanged", "ongatheringstatechange", "ongattserverdisconnected", "ongeometrychange",
	"ongestureflingstart", "ongesturelongpress", "ongestureshowpress", "ongesturetap", "ongesturetapdown",
	"ongesturetapunconfirmed", "ongotpointercapture", "onhashchange", "onhdrheadroomchange", "onicecandidate",
	"onicecandidateerror", "oniceconnectionstatechange", "onicegatheringstatechange", "oninactive", "oninput",
	"oninputreport", "oninputsourceschange", "oninstall", "oninstallresult", "oninterest", "oninterfacerequest",
	"oninvalid", "onjobstatechange", "onkeydown", "onkeyframerequest", "onkeypress", "onkeystatuseschange", "onkeyup",
	"onlanguagechange", "onleavepictureinpicture", "onlevelchange", "onload", "onloadeddata", "onloadedmetadata",
	"onloadend", "onloading", "onloadingdone", "onloadingerror", "onloadstart", "onlocation", "onloseinterest",
	"onlostpointercapture", "onmanagedconfigurationchange", "onmark", "onmessage", "onmessageerror", "onmidimessage",
	"onmousedown", "onmouseenter", "onmouseleave", "onmousemove", "onmouseout", "onmouseover", "onmouseup",
	"onmousewheel", "onmove", "onmute", "onnavigate", "onnavigateerror", "onnavigatesuccess", "onnegotiationneeded",
	"onnomatch", "onnotificationclick", "onnotificationclose", "onoffline", "ononline", "onopen", "onopenerchange",
	"onorientationchange", "onoverscrollcancel", "onoverscrollchanging", "onoverscrollend", "onoverscrollstart",
	"onpagehide", "onpagereveal", "onpageshow", "onpageswap", "onpaint", "onpaste", "onpause", "onpayerdetailchange",
	"onpaymentmethodchange", "onpaymentrequest", "onperiodicsync", "onplay", "onplaying", "onpointercancel",
	"onpointerdown", "onpointerenter", "onpointerleave", "onpointerlockchange", "onpointerlockerror", "onpointermove",
	"onpointerout", "onpointerover", "onpointerrawupdate", "onpointerup", "onpopoverhide", "onpopovershow",
	"onpopstate", "onprerenderingchange", "onprioritychange", "onprocessorerror", "onprogress", "onpromptaction",
	"onpromptdismiss", "onpush", "onpushsubscriptionchange", "onquotaoverflow", "onratechange", "onreading",
	"onreadingerror", "onreadystatechange", "onredraw", "onreflectionchange", "onrejectionhandled", "onrelease",
	"onremove", "onremovesourcebuffer", "onremovestream", "onremovetrack", "onrepeat", "onrepeatevent", "onreset",
	"onresize", "onresourcetimingbufferfull", "onresult", "onresume", "onrtcsenderencodedsource", "onrtctransform",
	"onsamplebufferfull", "onscreenschange", "onscroll", "onscrollend", "onscrollsnapchange", "onscrollsnapchanging",
	"onsearch", "onsecuritypolicyviolation", "onseeked", "onseeking", "onselect", "onselectedcandidatepairchange",
	"onselectend", "onselectionchange", "onselectstart", "onshippingaddresschange", "onshippingoptionchange", "onshow",
	"onsignalingstatechange", "onsinkchange", "onslotchange", "onsoundend", "onsoundstart", "onsourceclose",
	"onsourceended", "onsourceopen", "onspeechend", "onspeechstart", "onsqueeze", "onsqueezeend", "onsqueezestart",
	"onstalled", "onstart", "onstatechange", "onstop", "onstorage", "onstream", "onsubmit", "onsuccess", "onsuspend",
	"onsync", "onterminate", "ontextformatupdate", "ontextinput", "ontextupdate", "ontimeout", "ontimeupdate",
	"ontimezonechange", "ontoggle", "ontonechange", "ontoolactivated", "ontoolcancel", "ontoolchange", "ontouchcancel",
	"ontouchend", "ontouchmove", "ontouchstart", "ontrack", "ontransitioncancel", "ontransitionend", "ontransitionrun",
	"ontransitionstart", "ontypechange", "onuareplaceend", "onuareplacestart", "onunbounded", "onuncapturederror",
	"onunhandledrejection", "onunload", "onunmute", "onupdate", "onupdateend", "onupdatefound", "onupdatestart",
	"onupgradeneeded", "onvalidationstatuschange", "onversionchange", "onvisibilitychange", "onvisibilitymaskchange",
	"onvoiceschanged", "onvolumechange", "onwaiting", "onwaitingforkey", "onwebglcontextcreationerror",
	"onwebglcontextlost", "onwebglcontextrestored", "onwebkitanimationend", "onwebkitanimationiteration",
	"onwebkitanimationstart", "onwebkitbeforetextinserted", "onwebkiteditablecontentchanged",
	"onwebkitfullscreenchange", "onwebkitfullscreenerror", "onwebkitspeechchange", "onwebkittransitionend",
	"onwebkitvisibilitychange", "onwheel", "onwritablechange", "onwrite", "onwriteend", "onwritestart",
	"onzoomlevelchange"
};

/*
 * Tells whether a value is a trusted value the binding made, and gives its
 * kind and its string.  An object that only has the interface's prototype is
 * not one.  It runs nothing and allocates nothing.
 */
int
bind_trusted_value(
	vm_value value,
	int *kind,
	vm_value *string)
{
	struct vm_object *object;
	struct vm_cell *cell;
	const struct trusted_value *trusted;
	int is_object;
	int is_cell;

	/* A platform object the binding made, with a cell of a trusted value. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return 0;
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return 0;
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &trusted_value_type)
		return 0;

	/* Succeeded: the value's kind and string. */
	trusted = (const struct trusted_value *)cell;
	*kind = trusted->kind;
	*string = trusted->string;
	return 1;
}

/* The engine's code_like hook: a TrustedScript gives its string, which eval and Function compile in its place. */
int
bind_trusted_code(
	struct vm_realm *realm,
	vm_value value,
	vm_value *string)
{
	vm_value held;
	int kind;
	int trusted;

	UNUSED_PARAMETER(realm);

	/* Only a TrustedScript stands for code. */
	held = VM_VALUE_UNDEFINED;
	trusted = bind_trusted_value(value, &kind, &held);
	if (!trusted || kind != BIND_TRUSTED_SCRIPT)
		return 0;

	/* Succeeded: the code. */
	*string = held;
	return 1;
}

/*
 * Turns the value given to a sink of a document into the string the sink uses.
 * A document whose window requires no trusted value, or that has no window,
 * takes any value as it is; else a value the engine made of the sink's kind
 * gives its string, and anything else is judged.
 */
int
bind_trusted_apply(
	struct vm_realm *realm,
	struct dom_document *document,
	const struct bind_trusted_sink *sink,
	vm_value *value)
{
	struct bind_window *window;
	vm_value string;
	int kind;
	int given;
	int status;

	/* A document whose window requires nothing, or that has no window, takes any value. */
	window = bind_document_window(document);
	if (window == NULL || !window->trusted_required)
		return 0;

	/* A value the engine made of the sink's kind gives its string, whatever window made it. */
	given = bind_trusted_value(*value, &kind, &string);
	if (given && kind == sink->kind) {
		*value = string;
		return 0;
	}

	/* Any other value is a string the default policy may turn into one. */
	status = trusted_judge(realm, document, sink, value);
	return status;
}

/*
 * Judges the value given to an attribute of an element, whose namespace is a
 * DOM_NS_* and whose name is its local name, by the rules of the element's
 * window; prefix starts the exception's message.  An attribute that takes no
 * trusted value, and an element whose window requires none, are left as they
 * are.  The caller has pinned value.  Returns 0, VM_THROWN or an error number.
 */
int
bind_trusted_attribute(
	struct vm_realm *realm,
	struct dom_element *element,
	int ns,
	const struct vm_string *name,
	const char *prefix,
	vm_value *value)
{
	struct bind_trusted_sink sink;
	struct bind_window *window;
	char local[TRUSTED_NAME_SIZE];
	char attribute[TRUSTED_NAME_SIZE];
	char told[TRUSTED_NAME_SIZE + 32U];
	const char *owner;
	int element_namespace;
	int attribute_namespace;
	int handler;
	int differs;
	int read;
	int kind;
	int status;

	/* A window that requires nothing takes any value. */
	window = bind_document_window(element->node.document);
	if (window == NULL || !window->trusted_required)
		return 0;

	/* The names the table knows are short and in ASCII. */
	read = trusted_ascii(vm_value_cell(element->local_name), local, sizeof(local));
	if (!read)
		return 0;
	read = trusted_ascii(vm_value_cell((struct vm_string *)name), attribute, sizeof(attribute));
	if (!read)
		return 0;

	/* The kind of trusted value the attribute takes, if any. */
	element_namespace = trusted_dom_namespace(element->ns);
	attribute_namespace = trusted_dom_namespace(ns);
	kind = trusted_type_of(local, attribute, element_namespace, attribute_namespace, 0);
	if (kind == 0)
		return 0;

	/* What the sink is told as: a handler of any element, or the interface of the element that has it. */
	owner = "Element";
	handler = trusted_is_handler(attribute);
	if (!handler) {
		differs = strcmp(local, "embed");
		if (differs == 0)
			owner = "HTMLEmbedElement";
		differs = strcmp(local, "iframe");
		if (differs == 0)
			owner = "HTMLIFrameElement";
		differs = strcmp(local, "object");
		if (differs == 0)
			owner = "HTMLObjectElement";
		differs = strcmp(local, "script");
		if (differs == 0) {
			owner = "HTMLScriptElement";
			if (element_namespace == TRUSTED_NAMESPACE_SVG)
				owner = "SVGScriptElement";
		}
	}
	snprintf(told, sizeof(told), "%s %s", owner, attribute);

	/* The value is judged as at any sink. */
	sink.kind = kind;
	sink.prefix = prefix;
	sink.name = told;
	sink.null_empty = 0;
	status = bind_trusted_apply(realm, element->node.document, &sink, value);
	return status;
}

/*
 * The same for a property that reflects an attribute of an element of a tag
 * (DOM_TAG_*): one that takes a plain string is left as it is.  The caller has
 * pinned value.  Returns 0, VM_THROWN or an error number.
 */
int
bind_trusted_property(
	struct vm_realm *realm,
	struct dom_element *element,
	int tag,
	const char *attribute,
	vm_value *value)
{
	const struct trusted_reflection *reflection;
	struct bind_window *window;
	size_t index;
	int differs;
	int status;

	/* A window that requires nothing takes any value. */
	window = bind_document_window(element->node.document);
	if (window == NULL || !window->trusted_required)
		return 0;

	/* The sink of the property, when it is one that takes a trusted value. */
	for (index = 0; index < sizeof(trusted_reflections) / sizeof(trusted_reflections[0]); index++) {
		reflection = &trusted_reflections[index];
		if (reflection->tag != tag)
			continue;
		differs = strcmp(reflection->attribute, attribute);
		if (differs != 0)
			continue;
		status = bind_trusted_apply(realm, element->node.document, &reflection->sink, value);
		if (status != 0)
			return status;

		/* A script's text that passed is kept, and is not judged again when the script runs. */
		if (reflection->sink.kind == BIND_TRUSTED_SCRIPT)
			status = trusted_keep_script(realm, element, *value);
		return status;
	}

	/* Succeeded: the property takes a plain string. */
	return 0;
}

/*
 * The native trustedString(value, text, name): the string to use at the sink
 * of the name in this realm's window, from the value the page gave and the
 * string the prelude made of it.  A realm with no window takes the string as it
 * is.  Throws when the document refuses it.
 */
int
bind_trusted_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_trusted_sink *sink;
	const struct vm_string *asked;
	struct bind_window *window;
	vm_value value;
	vm_value text;
	vm_value name;
	vm_value string;
	vm_value made;
	size_t index;
	size_t mark;
	int is_text;
	int is_name;
	int equal;
	int given;
	int kind;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The prelude gives the page's value, its string and the sink's name. */
	*result = VM_VALUE_UNDEFINED;
	value = js_argument(args, count, 0);
	text = js_argument(args, count, 1);
	name = js_argument(args, count, 2);
	is_text = vm_value_is_string(text);
	is_name = vm_value_is_string(name);
	if (!is_text || !is_name)
		return EINVAL;

	/* The sink the name stands for. */
	asked = (const struct vm_string *)vm_value_as_cell(name);
	sink = NULL;
	for (index = 0; index < sizeof(trusted_named_sinks) / sizeof(trusted_named_sinks[0]); index++) {
		equal = vm_string_equal_ascii(asked, trusted_named_sinks[index].name);
		if (equal) {
			sink = &trusted_named_sinks[index];
			break;
		}
	}
	if (sink == NULL)
		return EINVAL;

	/* A realm with no window takes the string, and a value the engine made of the sink's kind gives its own. */
	*result = text;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	given = bind_trusted_value(value, &kind, &string);
	if (given && kind == sink->kind) {
		*result = string;
		return 0;
	}

	/* Any other value is judged by its string, which a slot keeps while the default policy's script runs. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	made = text;
	status = bind_trusted_apply(realm, window->document, sink, &made);
	if (status == 0)
		*result = made;
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * The native trustedInnerText(element, value): what innerText puts in the
 * element, from the value the page gave.  Only an HTML script in a document
 * that requires trusted values takes another; any other element gets the value
 * as it is.  Throws when the document refuses it.
 */
int
bind_trusted_inner_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	vm_value given;
	size_t mark;
	int is_script;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The value is used as it is, unless the element is an HTML script. */
	*result = js_argument(args, count, 1);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL)
		return 0;
	is_script = dom_element_is(node, DOM_NS_HTML, DOM_TAG_SCRIPT);
	if (!is_script)
		return 0;
	element = (struct dom_element *)node;

	/* The value is judged in a slot, which keeps it while the default policy's script runs. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &given);
	given = *result;
	status = bind_trusted_property(realm, element, DOM_TAG_SCRIPT, "innerText", &given);
	if (status == 0)
		*result = given;

	/* Succeeded or not: the judgement's status is reported. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Judges the text a script element is about to run, in a window that requires
 * trusted values, when it is not the text a setter's judgement or the parser
 * left (none is as the empty one): text gets the text to run, or *allowed is
 * cleared.  The element does not keep what is judged here: one that does not
 * start is judged again when it is next prepared.  A default policy's
 * exception refuses the script and is dropped.  Script may run; the caller has
 * rooted the element.  Returns 0 or an error number.
 */
int
bind_trusted_script_text(
	struct bind_window *window,
	struct dom_element *script,
	struct wb_units *text,
	int *allowed)
{
	const struct bind_trusted_sink *sink;
	struct vm_realm *realm;
	struct wb_units kept;
	vm_value value;
	size_t mark;
	int differs;
	int same;
	int status;

	/* A window that requires nothing, or whose sandbox runs no script, judges none. */
	*allowed = 1;
	if (!window->trusted_required)
		return 0;
	if ((window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* The text that was judged or parsed before. */
	wb_units_init(&kept);
	status = 0;
	if (script->script_text != NULL)
		status = vm_string_append_units(script->script_text, &kept);
	if (status != 0) {
		wb_units_release(&kept);
		return status;
	}

	/* The same text needs no judgement again. */
	same = 0;
	if (kept.length == text->length) {
		differs = 0;
		if (text->length != 0)
			differs = memcmp(kept.data, text->data, text->length * sizeof(*text->data));
		if (differs == 0)
			same = 1;
	}
	wb_units_release(&kept);
	if (same)
		return 0;

	/* The sink is told by the element's namespace. */
	sink = &trusted_script_sink;
	if (script->ns == DOM_NS_SVG)
		sink = &trusted_svg_script_sink;

	/* The text is judged in a slot, which keeps it while the default policy's script runs. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	value = VM_VALUE_UNDEFINED;
	status = bind_units(realm, text->data, text->length, &value);
	if (status == 0)
		status = bind_trusted_apply(realm, script->node.document, sink, &value);

	/* A refusal and a default policy's exception only stop the script. */
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		*allowed = 0;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The text to run is the one the judgement gave. */
	if (status == 0) {
		wb_units_clear(text);
		status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), text);
	}

	/* A task asked to end is noted for the window. */
	if (status == VM_TERMINATED)
		bind_window_terminated(window);

	/* Succeeded or not: the status is reported. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Judges a string that eval or (with function) a Function constructor makes
 * into code, for a document that requires trusted values.  A default policy
 * may only give back the string as it was; a policy's exception, another
 * string or no string refuses it (which a report-only policy lets through
 * when the default gave no string).  Returns 0 to let the string be compiled,
 * VM_THROWN with the EvalError thrown, or an error number.  It may run script.
 */
int
bind_trusted_compile(
	struct vm_realm *realm,
	struct dom_document *document,
	const struct vm_string *source,
	int function)
{
	const struct bind_trusted_sink *sink;
	struct bind_window *window;
	struct wb_buffer requirement;
	vm_value keeper;
	vm_value text;
	vm_value returned;
	size_t skip;
	size_t mark;
	int is_string;
	int equal;
	int allowed;
	int status;

	/* A document with no window takes any string. */
	window = bind_document_window(document);
	if (window == NULL)
		return 0;
	sink = &trusted_eval_sink;
	if (function)
		sink = &trusted_function_sink;

	/* The document and the strings live across the default policy's script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &keeper);
	vm_pin_local(realm->heap, &text);
	vm_pin_local(realm->heap, &returned);
	keeper = vm_value_cell(&document->node.cell);
	text = vm_value_cell(source);
	wb_buffer_init(&requirement);

	/* The default policy's own exception is not the one eval throws. */
	status = trusted_ask_default(realm, window, sink, &text, &returned);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		goto refuse;
	}
	if (status != 0)
		goto cleanup;

	/* A string from the default policy must be the one it was given. */
	is_string = vm_value_is_string(returned);
	if (is_string) {
		equal = vm_string_equal((const struct vm_string *)vm_value_as_cell(returned), (const struct vm_string *)vm_value_as_cell(text));
		if (equal)
			goto cleanup;
		goto refuse;
	}

	/* The violation, whose sample of a function begins after its name; a report-only policy lets the string through. */
	skip = 0;
	if (function)
		skip = trusted_after_anonymous((const struct vm_string *)vm_value_as_cell(text));
	status = trusted_violation(document, sink, returned, &text, skip, &allowed, &requirement);
	if (status != 0)
		goto cleanup;
	if (allowed)
		goto cleanup;

refuse:
	status = vm_throw_error(realm, VM_ERROR_EVAL, "Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements.");

cleanup:
	wb_buffer_release(&requirement);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Judges the decoded script of a javascript: URL in the window it is about to
 * run in, which requires trusted values: judged gets the script to run, or
 * *allowed is cleared.  A default policy's exception refuses the URL and is
 * dropped.  Runs the microtasks the default policy queued.  Returns 0 or an
 * error number.
 */
int
bind_trusted_url_script(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	struct wb_units *judged,
	int *allowed)
{
	struct vm_heap *heap;
	vm_value value;
	void *unit;
	size_t mark;
	int status;

	/* The script lives in a slot while the default policy's script runs. */
	*allowed = 1;
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &value);
	value = VM_VALUE_UNDEFINED;
	status = bind_units(window->realm, source, length, &value);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The judgement is a unit of work of its own, as a task from outside any script needs one. */
	unit = bind_unit_begin(window, 0);
	status = bind_trusted_apply(window->realm, window->document, &trusted_url_sink, &value);

	/* A refusal and a default policy's exception only stop the URL. */
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		*allowed = 0;
		status = 0;
	}

	/* The script to run is the one the judgement gave. */
	if (status == 0 && *allowed)
		status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), judged);

	/* The microtasks the default policy queued run before the script. */
	if (status == 0)
		status = bind_checkpoint(window);

	/* A task asked to end is noted for the window. */
	if (status == VM_TERMINATED)
		bind_window_terminated(window);
	bind_unit_end(unit);

	/* Succeeded or not: the status is reported. */
	return vm_pin_return(heap, mark, status);
}

/* Keeps the text a script element may run without another judgement: a trusted value's, or a judged one (0, VM_THROWN or an error number). */
static int
trusted_keep_script(
	struct vm_realm *realm,
	struct dom_element *script,
	vm_value text)
{
	struct vm_string *kept;
	int status;

	/* A string that never moves, which the element holds. */
	status = bind_to_string(realm, text, &kept);
	if (status != 0)
		return status;
	script->script_text = kept;
	dom_node_barrier(&script->node, kept);

	/* Succeeded: the element keeps the text. */
	return 0;
}

/*
 * Judges a value that is no trusted value of the sink's kind: its string goes
 * to the window's default policy, and without a string from that, the
 * document's policies are told of the violation and may refuse it.  Returns 0
 * with *value the string to use, VM_THROWN or an error number.
 */
static int
trusted_judge(
	struct vm_realm *realm,
	struct dom_document *document,
	const struct bind_trusted_sink *sink,
	vm_value *value)
{
	struct bind_window *window;
	struct wb_buffer requirement;
	struct wb_buffer message;
	vm_value keeper;
	vm_value text;
	vm_value returned;
	size_t mark;
	int is_string;
	int allowed;
	int status;

	/* The values live across the scripts that run; a script may move the element away from the document. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &keeper);
	vm_pin_local(realm->heap, &text);
	vm_pin_local(realm->heap, &returned);
	keeper = vm_value_cell(&document->node.cell);
	wb_buffer_init(&requirement);
	wb_buffer_init(&message);

	/* The value's string, taken once. */
	if (sink->null_empty && *value == VM_VALUE_NULL)
		status = bind_units(realm, NULL, 0, &text);
	else
		status = bind_value_to_string(realm, *value, &text);
	if (status != 0)
		goto cleanup;

	/* The conversion ran script, so the window is asked again. */
	window = bind_document_window(document);
	if (window == NULL || !window->trusted_required) {
		*value = text;
		goto cleanup;
	}

	/* The default policy, when it has a callback of the kind, gives the string. */
	status = trusted_ask_default(realm, window, sink, &text, &returned);
	if (status != 0)
		goto cleanup;
	is_string = vm_value_is_string(returned);
	if (is_string) {
		*value = returned;
		goto cleanup;
	}

	/* The violation; a report-only policy lets the string through. */
	status = trusted_violation(document, sink, returned, &text, 0U, &allowed, &requirement);
	if (status != 0)
		goto cleanup;
	if (allowed) {
		*value = text;
		goto cleanup;
	}

	/* The refusal, as the sink words it. */
	status = wb_buffer_printf(&message, "%s: %s", sink->prefix, wb_buffer_string(&requirement));
	if (status == 0)
		status = vm_throw_type_error(realm, wb_buffer_string(&message));

cleanup:
	wb_buffer_release(&message);
	wb_buffer_release(&requirement);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Asks a window's default policy for the string to use of a sink's text;
 * without a default policy *returned is VM_VALUE_EMPTY.  text and returned are
 * slots the caller has pinned.  Returns 0, VM_THROWN or an error number.
 */
static int
trusted_ask_default(
	struct vm_realm *realm,
	struct bind_window *window,
	const struct bind_trusted_sink *sink,
	const vm_value *text,
	vm_value *returned)
{
	vm_value arguments[3];
	vm_value function;
	size_t mark;
	int status;

	/* A window without a default policy gives nothing. */
	*returned = VM_VALUE_EMPTY;
	if (window->trusted_default == NULL)
		return 0;

	/* The callback of the sink's kind, told the string and the sink's name. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 3U);
	arguments[0] = vm_value_int32(sink->kind);
	arguments[1] = *text;
	status = bind_string(realm, sink->name, &arguments[2]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	function = vm_value_cell(window->trusted_default);
	status = vm_call(realm, function, VM_VALUE_UNDEFINED, arguments, 3U, returned);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Finds where the text of a function a constructor made ends its name, just
 * after "anonymous", which comes within its first words; 0 when it is not
 * there.
 */
static size_t
trusted_after_anonymous(
	const struct vm_string *source)
{
	static const char name[] = "anonymous";
	size_t length;
	size_t start;
	size_t index;

	/* The first place the word is found, past "(async function* " at most. */
	length = sizeof(name) - 1U;
	for (start = 0; start + length <= source->length && start < 32U; start++) {
		for (index = 0; index < length; index++) {
			if (vm_string_at(source, (uint32_t)(start + index)) != (uint16_t)name[index])
				break;
		}
		if (index == length)
			return start + length;
	}

	/* Succeeded in looking: there is no name to leave out. */
	return 0;
}

/*
 * Tells a document's policies that a sink was given a string it may not use,
 * and reports in *allowed whether they let it through (a document that lost its
 * window refuses).  returned is what the default policy gave instead (empty
 * without one), which the requirement's words say; they are stored in
 * requirement.  The sample leaves out the first skip units of text, which the
 * caller has pinned.  Returns 0 or an error number.
 */
static int
trusted_violation(
	struct dom_document *document,
	const struct bind_trusted_sink *sink,
	vm_value returned,
	const vm_value *text,
	size_t skip,
	int *allowed,
	struct wb_buffer *requirement)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct wb_units units;
	const char *type;
	int status;

	/* What the document requires, which says why the default policy did not give it. */
	*allowed = 0;
	type = trusted_kind_name(sink->kind);
	if (returned == VM_VALUE_EMPTY)
		status = wb_buffer_printf(requirement, "This document requires '%s' assignment.", type);
	else if (returned == VM_VALUE_UNDEFINED)
		status = wb_buffer_printf(requirement, "This document requires '%s' assignment and no 'default' policy for '%s' has been defined.", type, type);
	else
		status = wb_buffer_printf(requirement, "This document requires '%s' assignment and the 'default' policy failed to execute.", type);
	if (status != 0)
		return status;

	/* A frame the default policy removed has no window to ask, and refuses. */
	window = bind_document_window(document);
	if (window == NULL)
		return 0;

	/* The characters the sample is taken from. */
	wb_units_init(&units);
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(*text), &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The policies are told of the violation and say whether it is refused. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_TRUSTED_SINK;
	request.text = units.data;
	request.text_length = units.length;
	if (skip != 0U && skip <= units.length) {
		request.text = units.data + skip;
		request.text_length = units.length - skip;
	}
	request.sink = sink->name;
	request.requirement = wb_buffer_string(requirement);
	*allowed = 1;
	status = bind_csp_check(window, &request, allowed, NULL);
	wb_units_release(&units);
	return status;
}

/* The table's namespace of a namespace of the DOM (DOM_NS_*). */
static int
trusted_dom_namespace(
	int ns)
{
	/* The namespaces the table tells apart. */
	if (ns == DOM_NS_HTML)
		return TRUSTED_NAMESPACE_HTML;
	if (ns == DOM_NS_SVG)
		return TRUSTED_NAMESPACE_SVG;
	if (ns == DOM_NS_MATHML)
		return TRUSTED_NAMESPACE_MATHML;
	if (ns == DOM_NS_XLINK)
		return TRUSTED_NAMESPACE_XLINK;
	if (ns == DOM_NS_NONE)
		return TRUSTED_NAMESPACE_NONE;

	/* Succeeded: another one. */
	return TRUSTED_NAMESPACE_OTHER;
}

/*
 * The kind of trusted value an attribute (property 0) or a property (property
 * 1) of an element takes, or 0.  The names are as given: the element's local
 * name and an attribute's name in lower case, the namespaces as their URLs'
 * enum (trusted_namespace_of).
 */
static int
trusted_type_of(
	const char *element,
	const char *name,
	int element_namespace,
	int attribute_namespace,
	int property)
{
	const struct trusted_sink *sink;
	size_t index;
	int handler;
	int differs;

	/* innerHTML and outerHTML take a TrustedHTML on any element. */
	if (property) {
		differs = strcmp(name, "innerHTML");
		if (differs == 0)
			return BIND_TRUSTED_HTML;
		differs = strcmp(name, "outerHTML");
		if (differs == 0)
			return BIND_TRUSTED_HTML;
	}

	/* An event handler attribute takes a TrustedScript on any element of HTML, SVG or MathML. */
	if (!property && attribute_namespace == TRUSTED_NAMESPACE_NONE && element_namespace != TRUSTED_NAMESPACE_OTHER) {
		handler = trusted_is_handler(name);
		if (handler)
			return BIND_TRUSTED_SCRIPT;
	}

	/* The members of single elements. */
	for (index = 0; index < sizeof(trusted_sinks) / sizeof(trusted_sinks[0]); index++) {
		sink = &trusted_sinks[index];
		if (sink->property != property || sink->element_namespace != element_namespace)
			continue;
		differs = strcmp(sink->element, element);
		if (differs != 0)
			continue;
		differs = strcmp(sink->name, name);
		if (differs != 0)
			continue;

		/* An SVG script's href may be in the XLink namespace; the other attributes are in none. */
		if (!property && attribute_namespace != TRUSTED_NAMESPACE_NONE) {
			if (element_namespace != TRUSTED_NAMESPACE_SVG || attribute_namespace != TRUSTED_NAMESPACE_XLINK)
				continue;
		}
		return sink->kind;
	}

	/* Succeeded: the member takes a plain string. */
	return 0;
}

/*
 * Puts the window's trustedTypes on its global object: an accessor with no
 * setter, whose getter makes the policy factory the first time.
 */
int
bind_trusted_install(
	struct bind_window *window)
{
	struct vm_realm *realm;
	struct vm_function *getter;
	struct vm_accessor *accessor;
	vm_value held;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held);

	/* The getter. */
	error = js_builtin_function(realm, "get trustedTypes", 0, trusted_get, NULL, &getter);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	held = vm_value_cell(getter);

	/* The accessor as the window's property. */
	accessor = vm_accessor_create(realm->heap, held, VM_VALUE_UNDEFINED);
	if (accessor == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_value(realm, realm->global, "trustedTypes", vm_value_cell(accessor),
	    VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the property is there. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* make(kind, string): a new trusted value of the kind, whose prototype is its interface's of this window. */
static int
trusted_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct trusted_value *trusted;
	struct vm_object *prototype;
	struct vm_object *object;
	const char *name;
	vm_value kind_value;
	vm_value string;
	vm_value cell;
	vm_value made;
	uint32_t number;
	int is_string;
	int kind;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The kind and the string, which the script has made. */
	kind_value = js_argument(args, count, 0);
	string = js_argument(args, count, 1);
	is_string = vm_value_is_string(string);
	if (!vm_value_is_int32(kind_value) || !is_string)
		return EINVAL;
	kind = vm_value_as_int32(kind_value);
	name = trusted_kind_name(kind);
	if (name == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &string);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &cell);

	/* The interface's prototype; a window that has let its table go has none. */
	window = bind_window_of(realm);
	if (window == NULL || window->surface_objects == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}
	error = bind_surface_number(name, &number);
	if (error != 0)
		return EINVAL;
	prototype = NULL;
	error = bind_surface_prototype(window, number, &prototype);
	if (error != 0)
		return error;

	/* The object. */
	object = vm_object_create(realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	made = vm_value_cell(object);

	/* The cell with the kind and the string, which the object keeps. */
	trusted = vm_heap_alloc(realm->heap, &trusted_value_type, sizeof(*trusted));
	if (trusted == NULL)
		return ENOMEM;
	trusted->kind = kind;
	trusted->string = string;
	cell = vm_value_cell(trusted);
	vm_heap_barrier_value(realm->heap, &trusted->cell, string);
	object = vm_object_of(made);
	object->kind = VM_KIND_PLATFORM;
	vm_write(realm->heap, object, &object->internal, cell);

	/* Succeeded: the value. */
	*result = made;
	return 0;
}

/* text(value, kind): the string of a trusted value of the kind, or undefined. */
static int
trusted_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value value;
	vm_value kind_value;
	vm_value string;
	int kind;
	int trusted;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The value and the kind asked for. */
	value = js_argument(args, count, 0);
	kind_value = js_argument(args, count, 1);
	if (!vm_value_is_int32(kind_value))
		return EINVAL;
	string = VM_VALUE_UNDEFINED;
	trusted = bind_trusted_value(value, &kind, &string);

	/* Succeeded: the string, or undefined for anything else. */
	*result = VM_VALUE_UNDEFINED;
	if (trusted && kind == vm_value_as_int32(kind_value))
		*result = string;
	return 0;
}

/* attributeType(element, attribute, elementNs, attrNs): the name of the kind the attribute takes, or null. */
static int
trusted_attribute_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	char element[TRUSTED_NAME_SIZE];
	char attribute[TRUSTED_NAME_SIZE];
	const char *name;
	int element_namespace;
	int attribute_namespace;
	int element_read;
	int attribute_read;
	int kind;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The names, in lower case as the script gives them. */
	element_read = trusted_ascii(js_argument(args, count, 0), element, sizeof(element));
	attribute_read = trusted_ascii(js_argument(args, count, 1), attribute, sizeof(attribute));
	element_namespace = trusted_namespace_of(js_argument(args, count, 2), TRUSTED_NAMESPACE_HTML);
	attribute_namespace = trusted_namespace_of(js_argument(args, count, 3), TRUSTED_NAMESPACE_NONE);

	/* The table's answer. */
	*result = VM_VALUE_NULL;
	if (!element_read || !attribute_read)
		return 0;
	kind = trusted_type_of(element, attribute, element_namespace, attribute_namespace, 0);
	name = trusted_kind_name(kind);
	if (name == NULL)
		return 0;
	error = js_builtin_string(realm, name, result);
	if (error != 0)
		return error;

	/* Succeeded: the name of the kind. */
	return 0;
}

/* propertyType(element, property, elementNs): the name of the kind the property takes, or null. */
static int
trusted_property_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	char element[TRUSTED_NAME_SIZE];
	char property[TRUSTED_NAME_SIZE];
	const char *name;
	int element_namespace;
	int element_read;
	int property_read;
	int kind;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The names: the element's in lower case, the property's as it is. */
	element_read = trusted_ascii(js_argument(args, count, 0), element, sizeof(element));
	property_read = trusted_ascii(js_argument(args, count, 1), property, sizeof(property));
	element_namespace = trusted_namespace_of(js_argument(args, count, 2), TRUSTED_NAMESPACE_HTML);

	/* The table's answer. */
	*result = VM_VALUE_NULL;
	if (!element_read || !property_read)
		return 0;
	kind = trusted_type_of(element, property, element_namespace, TRUSTED_NAMESPACE_NONE, 1);
	name = trusted_kind_name(kind);
	if (name == NULL)
		return 0;
	error = js_builtin_string(realm, name, result);
	if (error != 0)
		return error;

	/* Succeeded: the name of the kind. */
	return 0;
}

/* typeMapping(): a new object of the elements' attributes and properties that take a trusted value. */
static int
trusted_type_mapping(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value mapping;
	size_t index;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The object, one property per element. */
	vm_pin_local(realm->heap, &mapping);
	error = trusted_new_object(realm, &mapping);
	if (error != 0)
		return error;
	for (index = 0; index < sizeof(trusted_elements) / sizeof(trusted_elements[0]); index++) {
		error = trusted_element_mapping(realm, trusted_elements[index], &mapping);
		if (error != 0)
			return error;
	}

	/* The members every element has. */
	error = trusted_every_mapping(realm, &mapping);
	if (error != 0)
		return error;

	/* Succeeded: the mapping. */
	*result = mapping;
	return 0;
}

/*
 * allowPolicy(name, duplicate): asks the document's Content-Security-Policies
 * whether a policy of the name may be made (duplicate: one of the name was
 * made before); a violation is reported.
 */
static int
trusted_allow_policy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct wb_units units;
	vm_value name;
	vm_value duplicate;
	int allowed;
	int is_string;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The name and whether it was made before. */
	name = js_argument(args, count, 0);
	duplicate = js_argument(args, count, 1);
	is_string = vm_value_is_string(name);
	if (!is_string)
		return EINVAL;

	/* A window that is gone allows nothing to be told and refuses nothing. */
	*result = vm_value_boolean(1);
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;

	/* The name's characters, which the report quotes. */
	wb_units_init(&units);
	error = vm_string_append_units((const struct vm_string *)vm_value_as_cell(name), &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* The policies' verdict. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_TRUSTED_POLICY;
	request.text = units.data;
	request.text_length = units.length;
	request.duplicate = vm_to_boolean(duplicate);
	allowed = 1;
	error = bind_csp_check(window, &request, &allowed, NULL);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: whether the policy may be made. */
	*result = vm_value_boolean(allowed);
	return 0;
}

/*
 * setDefault(function): keeps the window's default policy, as a function of
 * (kind, input, sink) that gives undefined when the policy has no callback of
 * the kind, null when the callback gave nothing, and else the string.
 */
static int
trusted_set_default(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value function;
	int callable;

	UNUSED_PARAMETER(this_value);

	/* The function the script made. */
	function = js_argument(args, count, 0);
	callable = vm_value_is_callable(function);
	if (!callable)
		return EINVAL;

	/* The window keeps it (its trace marks it). */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	window->trusted_default = vm_value_as_cell(function);

	/* Succeeded: kept. */
	return 0;
}

/* window.trustedTypes: the factory the script group makes once for the window. */
static int
trusted_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	struct bind_window *window;
	struct vm_object *group;
	vm_value held;
	vm_value function;
	vm_key key;
	uint32_t number;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window that has let its table go has none. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL)
		return 0;
	error = bind_surface_number("TrustedTypePolicyFactory", &number);
	if (error != 0)
		return EINVAL;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &held);
	vm_pin_local(realm->heap, &function);

	/* The group, and the function of it that gives the factory. */
	group = NULL;
	error = bind_surface_group(window, entry->group, &group);
	if (error != 0)
		return error;
	held = vm_value_cell(group);
	key = vm_key_from_ascii(realm->heap, "__factory");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_property_get(realm, &held, key, &function);
	if (error != 0)
		return error;
	error = vm_call(realm, function, VM_VALUE_UNDEFINED, NULL, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the factory. */
	return 0;
}

/* The interface name of a kind of trusted value, or NULL for no kind. */
static const char *
trusted_kind_name(
	int kind)
{
	/* The three interfaces. */
	switch (kind) {
	case BIND_TRUSTED_HTML:
		return "TrustedHTML";
	case BIND_TRUSTED_SCRIPT:
		return "TrustedScript";
	case BIND_TRUSTED_SCRIPT_URL:
		return "TrustedScriptURL";
	default:
		return NULL;
	}
}

/* Reads a string of ASCII characters that fits the buffer; 0 for anything else. */
static int
trusted_ascii(
	vm_value value,
	char *buffer,
	size_t size)
{
	const struct vm_string *string;
	size_t index;
	uint16_t unit;
	int is_string;

	/* A string that fits with its end. */
	is_string = vm_value_is_string(value);
	if (!is_string)
		return 0;
	string = (const struct vm_string *)vm_value_as_cell(value);
	if (string->length >= size)
		return 0;

	/* Each character, which must be ASCII and not the end. */
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit == 0U || unit > 0x7fU)
			return 0;
		buffer[index] = (char)unit;
	}
	buffer[string->length] = '\0';

	/* Succeeded: the text. */
	return 1;
}

/* The namespace a URL names; unset is what an empty string, null or undefined stands for. */
static int
trusted_namespace_of(
	vm_value value,
	int unset)
{
	char url[TRUSTED_NAME_SIZE];
	int read;
	int differs;

	/* Nothing given. */
	if (value == VM_VALUE_UNDEFINED || value == VM_VALUE_NULL)
		return unset;
	read = trusted_ascii(value, url, sizeof(url));
	if (!read)
		return TRUSTED_NAMESPACE_OTHER;
	if (url[0] == '\0')
		return unset;

	/* The namespaces the table tells apart. */
	differs = strcmp(url, "http://www.w3.org/1999/xhtml");
	if (differs == 0)
		return TRUSTED_NAMESPACE_HTML;
	differs = strcmp(url, "http://www.w3.org/2000/svg");
	if (differs == 0)
		return TRUSTED_NAMESPACE_SVG;
	differs = strcmp(url, "http://www.w3.org/1999/xlink");
	if (differs == 0)
		return TRUSTED_NAMESPACE_XLINK;

	/* Succeeded: another one. */
	return TRUSTED_NAMESPACE_OTHER;
}

/* Whether a name is an event handler attribute's. */
static int
trusted_is_handler(
	const char *name)
{
	size_t index;
	int differs;

	/* Every handler begins with "on", which the others do not need the search for. */
	if (name[0] != 'o' || name[1] != 'n')
		return 0;
	for (index = 0; index < sizeof(trusted_handlers) / sizeof(trusted_handlers[0]); index++) {
		differs = strcmp(trusted_handlers[index], name);
		if (differs == 0)
			return 1;
	}

	/* Succeeded: not a handler. */
	return 0;
}

/* Puts an element's entry of the type mapping: its attributes and its properties. */
static int
trusted_element_mapping(
	struct vm_realm *realm,
	const char *element,
	const vm_value *mapping)
{
	vm_value entry;
	vm_value side;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &entry);
	vm_pin_local(realm->heap, &side);

	/* The element's object. */
	error = trusted_new_object(realm, &entry);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put(realm, mapping, element, entry);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Its attributes. */
	error = trusted_new_object(realm, &side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put(realm, &entry, "attributes", side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_side_mapping(realm, element, 0, &side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Its properties. */
	error = trusted_new_object(realm, &side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put(realm, &entry, "properties", side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_side_mapping(realm, element, 1, &side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the element is in the mapping. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Puts the names of one element's attributes (property 0) or properties (1) with their kinds. */
static int
trusted_side_mapping(
	struct vm_realm *realm,
	const char *element,
	int property,
	const vm_value *side)
{
	const struct trusted_sink *sink;
	size_t index;
	int differs;
	int error;

	/* The table's rows of the element and the side. */
	for (index = 0; index < sizeof(trusted_sinks) / sizeof(trusted_sinks[0]); index++) {
		sink = &trusted_sinks[index];
		if (sink->property != property)
			continue;
		differs = strcmp(sink->element, element);
		if (differs != 0)
			continue;
		error = trusted_put_name(realm, side, sink->name, sink->kind);
		if (error != 0)
			return error;
	}

	/* Succeeded: the side is filled. */
	return 0;
}

/* Puts the entry "*" of the type mapping: the event handler attributes and innerHTML and outerHTML. */
static int
trusted_every_mapping(
	struct vm_realm *realm,
	const vm_value *mapping)
{
	vm_value entry;
	vm_value side;
	size_t index;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &entry);
	vm_pin_local(realm->heap, &side);

	/* The entry's object. */
	error = trusted_new_object(realm, &entry);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put(realm, mapping, "*", entry);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The event handler attributes. */
	error = trusted_new_object(realm, &side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put(realm, &entry, "attributes", side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	for (index = 0; index < sizeof(trusted_handlers) / sizeof(trusted_handlers[0]); index++) {
		error = trusted_put_name(realm, &side, trusted_handlers[index], BIND_TRUSTED_SCRIPT);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The two properties. */
	error = trusted_new_object(realm, &side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put(realm, &entry, "properties", side);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put_name(realm, &side, "innerHTML", BIND_TRUSTED_HTML);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put_name(realm, &side, "outerHTML", BIND_TRUSTED_HTML);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the entry is in the mapping. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Puts an ordinary property on an object held in a slot. */
static int
trusted_put(
	struct vm_realm *realm,
	const vm_value *object,
	const char *name,
	vm_value value)
{
	vm_value held;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	held = value;
	vm_pin_argument(realm->heap, &held);

	/* The property, as a literal makes it. */
	error = js_builtin_value(realm, vm_object_of(*object), name, held, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the object has the property. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Puts a member's name with its kind's interface name. */
static int
trusted_put_name(
	struct vm_realm *realm,
	const vm_value *object,
	const char *name,
	int kind)
{
	vm_value text;
	const char *kind_name;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &text);

	/* The kind's name as a string. */
	kind_name = trusted_kind_name(kind);
	if (kind_name == NULL)
		return vm_pin_return(realm->heap, mark, EINVAL);
	error = js_builtin_string(realm, kind_name, &text);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = trusted_put(realm, object, name, text);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the name is there. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes an empty ordinary object into a slot. */
static int
trusted_new_object(
	struct vm_realm *realm,
	vm_value *object)
{
	struct vm_object *made;

	/* An object of this realm. */
	made = vm_object_create(realm->heap, realm->object_prototype);
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: the object. */
	*object = vm_value_cell(made);
	return 0;
}

/* Marks the string a trusted value keeps. */
static void
trusted_value_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct trusted_value *trusted;

	/* The one value of the cell. */
	trusted = (struct trusted_value *)cell;
	vm_visit_value(visitor, &trusted->string);
}
