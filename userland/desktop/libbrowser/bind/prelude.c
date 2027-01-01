/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of the web platform written in the page's own language:
 * AbortController, URL and URLSearchParams (over the browser's
 * own URL parser), the session history (History, Location's navigation and
 * the Navigation API, over the natives that change the document's URL and
 * scroll to a fragment), and the smaller objects that scripts probe for
 * (Intl, matchMedia, MessageChannel).  The source is the files of
 * bind/prelude/, joined into prelude-source.inc (and bind/prelude/net.js into
 * prelude-net.inc) by tools/gen-prelude.py.
 */

#include "bind/internal.h"
#include "bind/webauthn-core.h"
#include "css/css.h"
#include "js/builtin.h"
#include "net/net.h"
#include "text/segment.h"
#include "base/collate.h"
#include "base/encoding.h"
#include "base/os-error.h"
#include "base/os-time.h"
#include "html/encoding.h"
#include "userland/desktop/portable.h"

#include <browser/browser.h>

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * A part of the source of a prelude: the text of a prelude is a list of them
 * in order (the generated files hold it so, each part a C string of its own,
 * because a C compiler takes only a string of so many bytes).
 */
struct prelude_piece {
	const char *text;
	size_t size;
};

/* The locale data of a language (a file of bind/intl/): an object literal the prelude evaluates when a page first uses the language. */
struct prelude_intl {
	const char *language;
	const struct prelude_piece *pieces;
	size_t count;
};

/* A script group of the surface table (a file of bind/surface-js/): a function expression the table's members call into. */
struct prelude_group {
	const char *name;
	const struct prelude_piece *pieces;
	size_t count;
};

/*
 * What publish asks of one object: which of its names are not members (an
 * interface object's length, name and prototype, else the prototype's
 * constructor).  The keys are the heap's atoms.
 */
struct prelude_publish {
	int constructor;
	vm_value length_key;
	vm_value name_key;
	vm_value prototype_key;
	vm_value constructor_key;
};

/* The features of window.open() the popup check reads by name. */
enum prelude_feature {
	PRELUDE_FEATURE_POPUP,
	PRELUDE_FEATURE_LOCATION,
	PRELUDE_FEATURE_TOOLBAR,
	PRELUDE_FEATURE_MENUBAR,
	PRELUDE_FEATURE_RESIZABLE,
	PRELUDE_FEATURE_SCROLLBARS,
	PRELUDE_FEATURE_STATUS,
	PRELUDE_FEATURE_COUNT
};

/* What a link's rel and a window.open() features string ask of a new window (prelude_open_tokens). */
struct prelude_open_features {
	int noopener;
	int noreferrer;
	int popup;
	/* The size of its page, in CSS pixels; 0 where none is asked for. */
	unsigned width;
	unsigned height;
};

#include "bind/prelude-source.inc"
#include "bind/prelude-net.inc"
#include "bind/prelude-intl.inc"
#include "bind/intl-zones.inc"
#include "bind/prelude-surface.inc"

/* The parts of a URL in the order the prelude reads them (enum net_url_part). */
#define PRELUDE_URL_PARTS	11

/* The most rectangles one textRects lists. */
#define PRELUDE_RECTS_MAX	1048576U

/* The most boundaries segmentEnds gives at once. */
#define PRELUDE_SEGMENTS_MAX	1024U

/* What the editing hook is asked (the prelude's editing.js holds the same numbers). */
#define PRELUDE_EDITING_TARGET		0
#define PRELUDE_EDITING_APPLY		1
#define PRELUDE_EDITING_MOVE		2
#define PRELUDE_EDITING_COMPOSE_TARGET	3
#define PRELUDE_EDITING_COMPOSE		4
#define PRELUDE_EDITING_AROUND_TARGET	5
#define PRELUDE_EDITING_AROUND		6
#define PRELUDE_EDITING_RANGE_START	7
#define PRELUDE_EDITING_NOTE		8
#define PRELUDE_EDITING_HISTORY		9
#define PRELUDE_EDITING_RESTORE		10

/* The arguments of the editing hook's note of a text control's edit. */
#define PRELUDE_EDITING_NOTE_ARGUMENTS	11U

/* Maps motion pseudo-element enum values to and from their CSS selector strings. */
struct prelude_pseudo_entry {
	int pseudo;
	const char *name;
};

/* Supported motion pseudo-element selector table shared by enumeration and endpoint lookup. */
static const struct prelude_pseudo_entry prelude_pseudo_entries[] = {
	{ CSS_PSEUDO_ELEMENT_BEFORE, "::before" },
	{ CSS_PSEUDO_ELEMENT_AFTER, "::after" },
	{ CSS_PSEUDO_ELEMENT_BACKDROP, "::backdrop" }
};

static int prelude_compile(struct bind_window *window, const struct prelude_piece *pieces, size_t count, vm_value *function);
static long prelude_feature_number(const char *value, size_t length);
static int prelude_feature_on(const char *value, size_t length);
static unsigned prelude_feature_size(const char *value, size_t length);
static int prelude_popup_requested(int named, const int *state);
static void prelude_open_tokens(const char *rel, const char *features, struct prelude_open_features *asked);
static int prelude_set_url(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_keep_listeners(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_keep_css(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_keep_animated_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_take_listeners(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_has_listeners(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_event_sources(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_navigate_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_navigate_top(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct bind_window *prelude_view_target(struct vm_realm *realm, const vm_value *args, unsigned count, int *error);
static int prelude_plan_form(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_plan_take(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_load_ended(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_drop_refresh(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_refresh_dropped(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_stop_loading(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void prelude_stop_navigation(struct bind_window *window);
static int prelude_navigator_local(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_navigator_base(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fully_active(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_stored_cloner(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_initial_blank(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_color_scheme(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_time_zone(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_language(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_intl_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_collate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_collate_setting(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, unsigned maximum, unsigned *setting);
static int prelude_segment_ends(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_zone_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_run_data(struct vm_realm *realm, const struct prelude_piece *pieces, size_t count, vm_value *result);
static int prelude_frame_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_event_trusted(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_event_uninitialize(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_joint_number(vm_value value, uint32_t *out);
static int prelude_scroll_fragment(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fire(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_element_target(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_form_query(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_form_units(struct vm_realm *realm, vm_value value, struct wb_units *units);
static int prelude_control_disabled(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_textarea_wrap_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_image_wanted(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_control_set_custom_error(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_control_user_edited(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_control_step_mismatch(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_control_datetime_partial(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fire_form_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_entry_list_busy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_form_charset(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_request_submit(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_reset_form(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct dom_element *prelude_form_argument(vm_value value);
static int prelude_form_action_allowed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_send_form(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_post_through(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct bind_window *prelude_post_window(struct vm_realm *realm);
static int prelude_form_bytes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_give_navigation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_take_navigation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_form_newlines(struct wb_units *units, struct wb_units *scratch);
static int prelude_report_as_document(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_custom_parse_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_follower(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_registry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_brand_platform(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_slot(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_slot_key(struct vm_realm *realm, vm_value name, vm_value *symbol);
static int prelude_slot_function(struct vm_realm *realm, vm_value slot, const char *name, unsigned length, vm_native native, vm_value symbol);
static int prelude_slot_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_slot_put(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_publish(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static uint32_t prelude_publish_attributes(void *context, vm_value key, uint32_t attributes);
static int prelude_define(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_define_operation(struct vm_realm *realm, vm_value value, vm_value key);
static int prelude_name_accessor(struct vm_realm *realm, vm_value accessor, const char *which, const char *prefix, vm_value key);
static void prelude_trace_descriptor(struct vm_heap *heap, void *context);
static int prelude_adopt_children(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_submitter(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_validator(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_validate_submission(struct bind_window *window, struct dom_element *form, int *valid);
static int prelude_set_refresh_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_wasm_source(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_node_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_paint_candidates(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_paint_unchanged(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_layout_waiting(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_focus(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_focused(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_has_focus(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_caret_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_press_extends(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_position_at(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_text_rects(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_popover(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_custom_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct dom_element *prelude_internals_element(const vm_value *args, unsigned count);
static int prelude_custom_forms(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_custom_states(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_internals_flags(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_internals_form(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_internals_shadow(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_internals_labels(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_custom_attributes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_custom_walk(struct dom_node *root, const struct vm_string *name, struct wb_vector *elements, struct wb_vector *roots);
static int prelude_custom_tree(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_javascript_url_allowed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_javascript_url_run(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_javascript_url_reaches(struct bind_window *source, struct bind_window *target);
static int prelude_javascript_url_text(const struct vm_string *url);
static int prelude_set_frame_proxy_maker(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_global(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_holds(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_remote(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_window_made(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_attribute_navigator(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_take_text_directive(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_text_directive(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_same_origin_navigator(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_attribute_navigate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_joint_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_page_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_joint_record(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_joint_traverse(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_joint_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct bind_window *prelude_history_window(struct vm_realm *realm);
static int prelude_history_held(struct bind_window *window);
static int prelude_history_hook(struct bind_window *window, int op, double number, vm_value *returned);
static int prelude_history_around(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_history_note(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_history_go(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_joint_go(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_joint_traverse_to(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_inside(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_window_post(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_storage_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_storage_post(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_window_closed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_window_relative(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_window_out_of_reach(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_window_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_window_wrapper(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_is_opaque(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_hides_url(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_secure_context(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_removed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_caller_url(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_leaving_document(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_ask_unload(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_origin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_owns_url(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_sandbox_flags(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_navigator_relation(struct vm_realm *realm, struct bind_window *source, struct bind_window *target, int *relation);
static int prelude_navigator_identity(struct bind_window *window, struct wb_buffer *origin, struct wb_buffer *url);
static int prelude_navigator_of_origin(const struct bind_window *window, const struct bind_origin *origin);
static int prelude_navigation_familial(struct vm_realm *realm, struct bind_window *window, vm_value kind, int *found, struct wb_buffer *target_text);
static int prelude_framebusting(struct vm_realm *realm, struct bind_window *window, vm_value kind, const char *target_url, const struct wb_buffer *origin, const struct wb_buffer *url, int *refusal);
static int prelude_navigation_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_incumbent_token(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_incumbent(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_call_as(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_callback_natives(struct vm_realm *realm, struct vm_object *natives);
static int prelude_navigation_judge(struct vm_realm *realm, struct bind_window *window, vm_value kind, const char *place, int *result);
static int prelude_window_navigate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_navigation_activation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_take_activation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_activated(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_open_picker(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_input_files(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_input_files(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_show_validation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_cross_origin_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_animation_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct dom_element *prelude_element_of(vm_value value);
static int prelude_timeline_measure(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_scroll(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_source(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timelines_enabled(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_live(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_timeline_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_count(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_inset_valid(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_unit(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_selection_changed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_selection_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_editing_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_control_restore(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_removals(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_editing_call(struct bind_window *window, struct dom_node *host, int what, int kind, vm_value data, vm_value extra, vm_value *returned, int *called);
static int prelude_editing_range(struct bind_window *window, struct dom_node *host, int what, int kind, vm_value data, vm_value extra, struct vm_cell **range);
static int prelude_composition_changed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_transition_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_transition_live(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_animation_tick(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_frame_time(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_animation_catch_up(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_time(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_transition_seen(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static float window_media_measure(void *context, int measure, int root);
static int prelude_media_matches(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_media_queries(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_media_query_array(struct vm_realm *realm, const struct wb_units *written, const struct wb_vector *ends, vm_value *result);
static int prelude_container_queries(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_media_query_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_cookie_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_svg_string_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_cookie_watch(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_viewport_exact(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_viewport_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_fullscreen_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fullscreen_enabled(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_ask_fullscreen(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_set_fullscreen(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fullscreen_note(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fullscreen_watch(struct bind_window *window, struct dom_element *element);
static void prelude_fullscreen_unwatch(struct bind_window *window, const struct dom_element *element);
static void prelude_fullscreen_removed(void *context, struct dom_node *removed);
static void prelude_fullscreen_ancestor(struct bind_window *window);
static struct bind_window *prelude_fullscreen_root(struct bind_window *window);
static int prelude_fullscreen_frame_ask(struct bind_window *root, struct dom_element *element, int enter);
static int prelude_fullscreen_able(struct bind_window *window);
static int prelude_fullscreen_element_call(struct bind_window *window, int op, struct dom_element *element, int *empty);
static int prelude_fullscreen_chain_enter(struct bind_window *root, struct dom_element *asker);
static int prelude_fullscreen_chain_leave(struct bind_window *root, struct dom_element *leaver);
static int prelude_fullscreen_chain_walk(struct bind_window *root, struct dom_element *leaver, int op);
static void prelude_fullscreen_tell_frame(struct bind_window *window, struct dom_element *element, int state);
static void prelude_fullscreen_tell_tree(struct bind_window *window, int state);
static int prelude_fullscreen_leave_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fullscreen_call(struct vm_cover cover, struct bind_window *window, int op, int state);
static int prelude_set_close_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_dialog_open(const struct bind_window *window);
static int prelude_set_close_needs(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_activation_stamp(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_is_constructor(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_close_call(struct bind_window *window, int op, struct dom_node *target, double client_x, double client_y, vm_value *answer);
static int prelude_top_layer_next(void);
static void prelude_top_layer_reveal(struct dom_node *node);
static int prelude_frame_hold(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_rendering_hold(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_rendering_end(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_view_transition(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_view_transition_active(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_view_transition_pseudo_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_transition_pseudo_string(struct vm_realm *realm, const struct bind_window *window, const struct dom_element *element, int pseudo, vm_value *result);
static int prelude_view_transition_keyframes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_view_transition_style(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_register_property(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_property_rule(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_view_transition_rule(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_palette_rule(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_palette_put(struct vm_realm *realm, vm_value *array, vm_value *item, uint32_t index, const uint16_t *units, size_t length);
static int prelude_resolve_property_url(void *argument, const struct vm_string *url, struct vm_string **resolved);
static int prelude_script_animation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_script_animation_time(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_easing(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_ease(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_animations(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_animation_sync(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_animation_control(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_animation_query(struct vm_realm *realm, const vm_value *args, unsigned count, struct css_motion_listed *item);
static int prelude_css_timeline(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_animation_timing(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_keyframe_offset(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_animation_range(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_range_write(const vm_value *args, uint32_t serial, int end, vm_value text, vm_value *result);
static int prelude_timeline_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_range_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_timeline_percent(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_transition_endpoints(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_css_color(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static const char *prelude_pseudo_name(int pseudo);
static int prelude_pseudo_from_string(const struct vm_string *string);
static int prelude_sheet_mark(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_sheet_adopt(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_sheet_adopted_count(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void prelude_request_visit(struct vm_visitor *visitor, void *context);
static int prelude_fonts_query(struct vm_realm *realm, const vm_value *args, unsigned count, struct css_canvas_font **font_out, uint32_t **points_out, size_t *used_out, int *valid_out);
static int prelude_fonts_declare(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fonts_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fonts_list(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fonts_describe(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fonts_matching(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fonts_drop(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_fonts_watch(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_rule_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_rule_replace(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_import_sheet(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_import_rewrite(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_utf8_argument(const vm_value *args, unsigned count, unsigned index, struct wb_buffer *out, int *present);
static int prelude_open_window(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_open_reach(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_opener_reaches(struct vm_realm *realm, struct bind_window *window);
static int prelude_download(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_downloads(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_can_open_window(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_opener_window(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_opener_leave(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_body_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, struct wb_buffer *out, int *present);
static int prelude_blob_argument(const vm_value *args, unsigned count, unsigned index, struct wb_buffer *type, int *has_blob, const unsigned char **bytes, size_t *length);
static int prelude_post_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned first, struct bind_post **post, int *refused);
static int prelude_form_type(const char *type);
static int prelude_header_line(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_encode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_decode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_decode_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_integrity_matches(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int prelude_choice_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, const char *const *names, int name_count, int *choice);

/* parseURL(input, base): the parts of the URL as an array of strings, or null when it does not parse; a TypeError when either is not a string. */
int
bind_prelude_parse_url(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct net_url base;
	struct net_url url;
	struct wb_buffer text;
	struct wb_buffer part;
	struct vm_string *string;
	vm_value parts[PRELUDE_URL_PARTS];
	int have_base;
	int present;
	int index;
	size_t slot;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;

	/* The input and the optional base as UTF-8 (a page may replace the String the prelude converts with). */
	wb_buffer_init(&text);
	wb_buffer_init(&part);
	status = prelude_utf8_argument(args, count, 0, &text, &present);
	if (status == 0 && !present)
		status = vm_throw_type_error(realm, "parseURL: parameter 1 is not a string.");
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	have_base = 0;
	if (js_argument(args, count, 1) != VM_VALUE_UNDEFINED) {
		status = prelude_utf8_argument(args, count, 1, &part, &present);
		if (status == 0 && !present) {
			wb_buffer_release(&text);
			wb_buffer_release(&part);
			return vm_throw_type_error(realm, "parseURL: parameter 2 is not a string.");
		}
		if (status == 0)
			status = net_url_parse(wb_buffer_string(&part), part.length, NULL, &base);
		if (status != 0) {
			wb_buffer_release(&text);
			wb_buffer_release(&part);
			return status == ENOMEM ? status : 0;
		}
		have_base = 1;
	}

	/* The parse. */
	status = net_url_parse(wb_buffer_string(&text), text.length, have_base ? &base : NULL, &url);
	if (have_base)
		net_url_release(&base);
	wb_buffer_release(&text);
	wb_buffer_release(&part);
	if (status != 0)
		return status == ENOMEM ? status : 0;

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < PRELUDE_URL_PARTS; slot++)
		parts[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, PRELUDE_URL_PARTS);

	/* Each part as a string. */
	for (index = 0; index < PRELUDE_URL_PARTS && status == 0; index++) {
		wb_buffer_init(&part);
		status = net_url_component(&url, index, &part);
		if (status == 0) {
			string = vm_string_from_utf8(realm->heap, part.data == NULL ? "" : wb_buffer_string(&part), part.length);
			if (string == NULL)
				status = ENOMEM;
			else
				parts[index] = vm_value_cell(string);
		}
		wb_buffer_release(&part);
	}
	net_url_release(&url);
	if (status != 0)
		return status;
	return js_builtin_array(realm, parts, PRELUDE_URL_PARTS, result);
}

/*
 * setURL(href): changes the document's URL within the document; false when the host cannot, or when the URL is not
 * one the document may take without loading another (another origin; for a URL neither http(s) nor file, another
 * path or query): the document's origin goes with its URL.
 */
static int
prelude_set_url(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer href;
	struct wb_buffer text;
	struct net_url current;
	struct net_url next;
	struct vm_string *url;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(0);

	/* A frame's URL belongs to its frame (a loaded frame's document keeps it in its own record), a page's to the page's host. */
	window = bind_window_of(realm);
	if (!window->owned && window->host.url_set == NULL)
		return 0;

	/* The href as UTF-8. */
	wb_buffer_init(&href);
	status = prelude_utf8_argument(args, count, 0, &href, &present);
	if (status != 0 || !present) {
		wb_buffer_release(&href);
		return status;
	}

	/* The document's URL now, and the new one resolved against it; a URL that does not parse leaves the old one. */
	wb_buffer_init(&text);
	status = bind_document_url(window->document, 0, &text);
	if (status == 0)
		status = net_url_parse(wb_buffer_string(&text), text.length, NULL, &current);
	wb_buffer_release(&text);
	wb_buffer_init(&text);
	if (status == 0) {
		status = net_url_parse(wb_buffer_string(&href), href.length, &current, &next);
		if (status == 0) {
			/* Only a URL the document may take (its origin stays), serialized. */
			if (!net_url_rewritable(&current, &next))
				status = EACCES;
			if (status == 0)
				status = net_url_serialize(&next, 0, &text);
			net_url_release(&next);
		}
		net_url_release(&current);
	}
	wb_buffer_release(&href);
	if (status != 0) {
		wb_buffer_release(&text);
		return status == ENOMEM ? status : 0;
	}

	/* The frame's document, or the page's host, takes the new URL. */
	if (window->owned && window->document->resource_url == NULL) {
		/* A blank document stays one. */
		status = bind_document_set_blank_url(window->document, wb_buffer_string(&text));
		window->document->url_epoch++;
	} else if (window->owned) {
		url = vm_string_from_utf8(window->document->heap, wb_buffer_string(&text), text.length);
		if (url == NULL) {
			status = ENOMEM;
		} else {
			/* What the document's base URL is made of changed with it. */
			window->document->resource_url = url;
			window->document->url_epoch++;
		}
	} else {
		status = window->host.url_set(window->host.context, wb_buffer_string(&text), text.length);
	}

	/* A frame's history keeps the URL too, for a move the embedding page asks of the document. */
	if (status == 0)
		bind_session_note_url(window, wb_buffer_string(&text));
	wb_buffer_release(&text);
	if (status == ENOMEM)
		return status;
	if (status != 0)
		return 0;

	/* Succeeded: the document has the new URL. */
	*result = vm_value_boolean(1);
	return 0;
}

/*
 * navigateFrame(url, policy, source, revalidate, body, type): points the window's own frame at the URL; whether it is a frame (a
 * top-level window is not).  A reload (revalidate) asks the server again, not only the cache.  The navigation carries
 * the URL of the document of source (the element that started it; else the window whose script asked) as its referrer,
 * under the referrer policy the hyperlink named (a token; else that document's).
 */
static int
prelude_navigate_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_window *navigator;
	const struct bind_window *source;
	const struct dom_node *node;
	struct wb_buffer location;
	struct wb_buffer referrer;
	struct wb_buffer token;
	struct bind_post *post;
	char *rules;
	int policy;
	int present;
	int started;
	int revalidate;
	int refused;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The URL as UTF-8. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(0);
	wb_buffer_init(&location);
	status = prelude_utf8_argument(args, count, 0, &location, &present);
	if (status != 0 || !present) {
		wb_buffer_release(&location);
		return status;
	}
	revalidate = vm_to_boolean(js_argument(args, count, 3));

	/* The hyperlink's referrer policy, if it named a known one. */
	policy = 0;
	wb_buffer_init(&token);
	status = prelude_utf8_argument(args, count, 1, &token, &present);
	if (status == 0 && present)
		policy = net_referrer_policy_parse(wb_buffer_string(&token), token.length, NET_REFERRER_PARSE_TOKEN);
	wb_buffer_release(&token);
	if (status != 0) {
		wb_buffer_release(&location);
		return status;
	}

	/* The window that started it (the document of the element that did, else the window whose script asked), and the referrer policy it is under. */
	navigator = window;
	if (window->navigation_depth != 0U && window->navigator != NULL)
		navigator = window->navigator;
	node = bind_node_of(js_argument(args, count, 2));
	source = node != NULL && node->document != NULL ? node->document->view : NULL;
	if (source == NULL)
		source = navigator;
	if (policy == 0)
		policy = bind_window_referrer_policy(source);
	if (policy == 0)
		policy = NET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;

	/* What a form posts to the frame; a body that is no form's navigates nowhere. */
	status = prelude_post_argument(realm, args, count, 4, &post, &refused);
	if (status != 0 || refused) {
		wb_buffer_release(&location);
		return status;
	}

	/* A reload of the page a form's POST brought would post again, which nothing asks the user about: it is not made. */
	if (revalidate && post == NULL && bind_session_is_posted(window)) {
		bind_console(window, BIND_CONSOLE_WARN, "The page a form's POST brought is not asked for again.");
		wb_buffer_release(&location);
		return 0;
	}

	/* The frame loads it at its next scan (a frame of another agent asks its parent's agent to load it, as its script's own navigation does). */
	started = 0;
	wb_buffer_init(&referrer);
	status = bind_window_referrer_url(source, &referrer);
	if (status != 0) {
		wb_buffer_release(&referrer);
		wb_buffer_release(&location);
		free(post);
		return status;
	}

	/* What the navigation carries of the source's document; without it nothing is navigated. */
	status = bind_navigation_rules(source, wb_buffer_string(&location), &rules);
	if (status != 0) {
		wb_buffer_release(&referrer);
		wb_buffer_release(&location);
		free(post);
		return status;
	}

	/* A frame of another agent asks its parent's agent to load it; one of this agent is pointed at it here. */
	if (window->frame == NULL && window->remote_session != NULL && !window->detached) {
		status = bind_window_request_navigation(window, navigator != window ? bind_window_origin(navigator) : NULL,
		    wb_buffer_string(&referrer), policy, wb_buffer_string(&location), revalidate ? BIND_NAVIGATION_REVALIDATE : 0,
		    rules, post);
		if (status == 0 && navigator == window)
			window->top_navigation_policy = policy;
		started = status == 0;
	} else {
		status = bind_frame_navigate(window, bind_window_origin(navigator), wb_buffer_string(&referrer), policy, wb_buffer_string(&location), location.length,
		    rules, post, &started);
		if (status == 0 && started)
			window->frame->child_revalidate = revalidate;
	}
	wb_buffer_release(&referrer);
	wb_buffer_release(&location);
	free(post);
	free(rules);
	if (status != 0)
		return status;

	/* Succeeded: whether the frame was pointed at the URL. */
	*result = vm_value_boolean(started);
	return 0;
}

/* A window's origin, serialized ("null" for an opaque one, or one without a web origin). */
static int
prelude_window_origin(
	struct bind_window *window,
	struct wb_buffer *origin)
{
	/* The origin the window's document runs with, decided before the window's script does. */
	return wb_buffer_append_string(origin, bind_window_origin(window)->text);
}

/* keepCss(name, function): keeps the function of the CSS namespace that the prelude writes, for the namespace's table to call. */
static int
prelude_keep_css(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_string *name;
	struct bind_window *window;
	vm_value given;
	vm_value function;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The prelude passes the member's name and its function. */
	given = js_argument(args, count, 0);
	function = js_argument(args, count, 1);
	if (!vm_value_is_string(given) || !vm_value_is_callable(function))
		return EINVAL;
	name = (const struct vm_string *)vm_value_as_cell(given);

	/* Only the two members the engine cannot make. */
	window = bind_window_of(realm);
	if (vm_string_equal_ascii(name, "registerProperty"))
		window->css_register_property = vm_value_as_cell(function);
	else if (vm_string_equal_ascii(name, "highlights"))
		window->css_highlights = vm_value_as_cell(function);
	else
		return EINVAL;

	/* Succeeded: the window keeps it. */
	return 0;
}

/* keepAnimatedValue(function, names): keeps the function that gives a property's animated value, and the names it knows. */
static int
prelude_keep_animated_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value function;
	vm_value names;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The prelude passes its function and its object of names. */
	function = js_argument(args, count, 0);
	names = js_argument(args, count, 1);
	if (!vm_value_is_callable(function) || !vm_value_is_object(names))
		return EINVAL;

	/* The window keeps both, which its trace marks. */
	window = bind_window_of(realm);
	window->css_animated_value = vm_value_as_cell(function);
	window->css_animated_keys = vm_value_as_cell(names);

	/* Succeeded: computedStyleMap reads animated values with them. */
	return 0;
}

/* keepListeners(value): keeps a value of this window for the document that replaces its frame's initial about:blank one, with the window's origin. */
static int
prelude_keep_listeners(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *string;
	struct wb_buffer origin;
	vm_value value;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &value);

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	value = js_argument(args, count, 0);
	if (window->frame == NULL || window->detached || !vm_value_is_object(value))
		return 0;
	wb_buffer_init(&origin);
	status = prelude_window_origin(window, &origin);
	string = NULL;
	if (status == 0) {
		string = vm_string_from_utf8(realm->heap, wb_buffer_string(&origin), origin.length);
		if (string == NULL)
			status = ENOMEM;
	}
	wb_buffer_release(&origin);
	if (status != 0)
		return status;
	window->frame->frame_listeners = vm_value_as_cell(value);
	window->frame->frame_listeners_origin = string;
	dom_node_barrier(&window->frame->node, string);
	dom_node_barrier(&window->frame->node, window->frame->frame_listeners);
	return 0;
}

/* takeListeners(): what keepListeners kept, when it was kept by a document of this window's origin; null otherwise (taken once). */
static int
prelude_take_listeners(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_cell *kept;
	struct vm_string *written;
	struct wb_buffer own;
	struct wb_buffer theirs;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->frame == NULL || window->frame->frame_listeners == NULL)
		return 0;
	kept = window->frame->frame_listeners;
	written = window->frame->frame_listeners_origin;
	window->frame->frame_listeners = NULL;
	window->frame->frame_listeners_origin = NULL;
	wb_buffer_init(&own);
	wb_buffer_init(&theirs);
	status = prelude_window_origin(window, &own);
	if (status == 0 && written != NULL)
		status = vm_string_to_utf8(written, &theirs);
	if (status == 0 && written != NULL && strcmp(wb_buffer_string(&own), "null") != 0 &&
	    strcmp(wb_buffer_string(&own), wb_buffer_string(&theirs)) == 0)
		*result = vm_value_cell(kept);
	wb_buffer_release(&own);
	wb_buffer_release(&theirs);
	return status == ENOMEM ? status : 0;
}

/* hasListeners(target): whether an event target has a listener now (an event handler that was cleared is none). */
static int
prelude_has_listeners(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_listeners *listeners;
	size_t index;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(0);
	status = bind_listeners_of(bind_window_of(realm), js_argument(args, count, 0), 0, &listeners);
	if (status == EINVAL)
		return 0;
	if (status != 0)
		return status;
	for (index = 0; listeners != NULL && index < listeners->count; index++) {
		if (!listeners->items[index].inactive) {
			*result = vm_value_boolean(1);
			break;
		}
	}
	return 0;
}

/*
 * navigateTop(url, replace, policy, source, body, type, revalidate, reload): asks the program to load the URL
 * in place of a top-level window's document (a later request replaces an
 * earlier one not yet carried out), with the referrer policy its hyperlink
 * asked for (a token; absent or "" for the document's) and the element that
 * started it (null: none), and the body and Content-Type a form's POST
 * carries (absent or undefined: not a POST).  revalidate asks the server again;
 * reload says it is the document's reload, not a refresh of its location.
 * Gives whether the window is a top-level one (a frame's is not, nor a detached one's).
 */
static int
prelude_navigate_top(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *source;
	struct dom_node *node;
	struct wb_buffer location;
	struct wb_buffer policy;
	struct wb_buffer referrer;
	struct bind_post *post;
	char *copy;
	char *rules;
	int refused;
	int activation;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a top-level window that is still shown asks. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(0);
	if (window == NULL || window->frame != NULL || window->detached)
		return 0;

	/* The URL as UTF-8. */
	wb_buffer_init(&location);
	status = prelude_utf8_argument(args, count, 0, &location, &present);
	if (status != 0 || !present) {
		wb_buffer_release(&location);
		return status;
	}
	copy = strdup(wb_buffer_string(&location));
	wb_buffer_release(&location);
	if (copy == NULL)
		return ENOMEM;

	/* What it posts, if anything; a body of a type no form sends navigates nothing. */
	status = prelude_post_argument(realm, args, count, 4, &post, &refused);
	if (status != 0 || refused) {
		free(copy);
		return status;
	}

	/* The window that started it: the document of the element that did, else the window whose script asked. */
	node = bind_node_of(js_argument(args, count, 3));
	source = node != NULL && node->document != NULL ? node->document->view : NULL;
	if (source == NULL)
		source = bind_window_incumbent(realm);

	/* What the navigation carries of that window's document, made before anything changes. */
	status = bind_navigation_rules(source, copy, &rules);
	if (status != 0) {
		free(copy);
		free(post);
		return status;
	}

	/* The request, which the program takes (bind_take_navigation). */
	if (getenv("BROWSER_NET_DUMP") != NULL)
		fprintf(stderr, "navigate: %.200s\n", copy);
	/* A submission planned before this one is dropped by it. */
	window->navigation_serial++;
	window->planned_form = 0;
	free(window->top_navigation_rules);
	window->top_navigation_rules = rules;
	free(window->top_navigation);
	free(window->top_navigation_post);
	window->top_navigation = copy;
	window->top_navigation_post = post;
	window->top_navigation_replace = vm_to_boolean(js_argument(args, count, 1));
	if (vm_to_boolean(js_argument(args, count, 6)))
		window->top_navigation_replace = BIND_NAVIGATION_REVALIDATE;
	window->top_navigation_reload = vm_to_boolean(js_argument(args, count, 7));
	window->top_navigation_foreign = 0;
	free(window->top_navigation_referrer);
	window->top_navigation_referrer = NULL;

	/* Whether a user's activation stands behind it (the one of the window that started it when another window's script asked). */
	activation = window->navigation_depth != 0U ? window->navigator_activation : (window->navigation_activation || bind_window_activation_take(window, 0));
	window->top_navigation_scripted = !activation;

	/* And whether it may use a text directive: that, or the activation the starting window's load still has, which it gives up. */
	window->top_navigation_token = activation || (source != NULL && source->text_token);
	if (source != NULL)
		source->text_token = 0;

	/* The hyperlink's referrer policy, if it named a known one. */
	window->top_navigation_policy = 0;
	wb_buffer_init(&policy);
	status = prelude_utf8_argument(args, count, 2, &policy, &present);
	if (status == 0 && present)
		window->top_navigation_policy = net_referrer_policy_parse(wb_buffer_string(&policy), policy.length, NET_REFERRER_PARSE_TOKEN);
	wb_buffer_release(&policy);
	if (status != 0)
		return status;

	/*
	 * Another window of this agent that asked (the document of the element that started it, else the window whose
	 * script asked): the referrer is its document, under its policy when the hyperlink named none.
	 */
	if (source != window && source->document != NULL && !source->detached) {
		wb_buffer_init(&referrer);
		status = bind_window_referrer_url(source, &referrer);
		copy = status == 0 ? strdup(wb_buffer_string(&referrer)) : NULL;
		wb_buffer_release(&referrer);
		if (status == 0 && copy == NULL)
			status = ENOMEM;
		if (status != 0)
			return status;
		window->top_navigation_referrer = copy;
		window->top_navigation_initiator = *bind_window_origin(source);
		if (window->top_navigation_policy == 0)
			window->top_navigation_policy = bind_window_referrer_policy(source);
		if (window->top_navigation_policy == 0)
			window->top_navigation_policy = NET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
	}
	*result = vm_value_boolean(1);
	return 0;
}

/*
 * Makes what a navigation posts, copying its Content-Type and body into one
 * allocation (free() releases it).  NULL without memory, and for a
 * Content-Type holding CR or LF, which would add header lines to the request.
 */
struct bind_post *
bind_post_create(
	const char *content_type,
	const unsigned char *body,
	size_t length)
{
	struct bind_post *post;
	const char *broken;
	char *text;
	size_t type_length;

	/* A Content-Type is one header line. */
	broken = strpbrk(content_type, "\r\n");
	if (broken != NULL)
		return NULL;

	/* Refuses a body too large to size the block. */
	type_length = strlen(content_type) + 1U;
	if (length > SIZE_MAX - sizeof(*post) - type_length)
		return NULL;

	/* The structure, then the type, then the body. */
	post = malloc(sizeof(*post) + type_length + length);
	if (post == NULL)
		return NULL;
	text = (char *)(post + 1);
	memcpy(text, content_type, type_length);
	if (length != 0)
		memcpy(text + type_length, body, length);
	post->content_type = text;
	post->body = (const unsigned char *)text + type_length;
	post->length = length;

	/* Succeeded: the caller owns the block. */
	return post;
}

/*
 * Takes the navigation a top-level window's script asked for: the URL
 * (the caller frees it), or NULL for none; *replace says whether it takes
 * the place of the current entry of the history, *policy is the
 * referrer policy its hyperlink asked for (a NET_REFERRER_*; 0: the
 * document's), and *post is what it posts (NULL: not a POST), which the
 * caller frees.
 */
char *
bind_take_navigation(
	struct bind_window *window,
	int *replace,
	int *policy,
	struct bind_post **post,
	char **rules)
{
	char *location;

	/* Nothing asked. */
	*rules = NULL;
	*post = NULL;
	*replace = 0;
	*policy = 0;
	if (window == NULL || window->top_navigation == NULL)
		return NULL;

	/* The request, handed over. */
	location = window->top_navigation;
	*replace = window->top_navigation_replace;
	*policy = window->top_navigation_policy;
	*post = window->top_navigation_post;
	window->top_navigation_post = NULL;
	*rules = window->top_navigation_rules;
	window->top_navigation_rules = NULL;
	window->top_navigation = NULL;
	window->top_navigation_replace = 0;
	window->top_navigation_reload = 0;
	window->top_navigation_policy = 0;
	window->top_navigation_scripted = 0;
	window->top_navigation_token = 0;
	free(window->top_navigation_referrer);
	window->top_navigation_referrer = NULL;
	return location;
}

/* Tells whether a top-level window's script called window.stop() since this was last asked. */
int
bind_take_stop(
	struct bind_window *window)
{
	int stopped;

	/* Told once. */
	if (window == NULL)
		return 0;
	stopped = window->top_stop;
	window->top_stop = 0;
	return stopped;
}

/* Tells whether a top-level window's script asked for a navigation or a new window that the program has not taken yet. */
int
bind_navigation_pending(
	const struct bind_window *window)
{
	int planned;

	/* A form's submission waits for its task as a navigation does. */
	if (window == NULL)
		return 0;
	planned = bind_submission_planned(window);
	return window->top_navigation != NULL || window->open_request != NULL || window->history_go != 0 || window->top_stop || planned;
}

/* Tells whether a form's submission is planned for a window: one whose task will still run. */
int
bind_submission_planned(
	const struct bind_window *window)
{
	const struct bind_window *walk;

	/* Nothing was planned, or a navigation since dropped it. */
	if (window->planned_form == 0)
		return 0;
	if (window->host.windows == NULL)
		return 1;

	/* The task is the form's window's: it runs while that window is among the live ones. */
	for (walk = *window->host.windows; walk != NULL; walk = walk->list_next) {
		if (walk == window->planned_from)
			return !walk->detached;
	}

	/* The form's window went, and its task with it. */
	return 0;
}

/* Gives a window the number of entries of the session history before and after its document. */
void
bind_window_set_history(
	struct bind_window *window,
	uint32_t before,
	uint32_t after)
{
	window->history_before = before;
	window->history_after = after;
}

/* Tells how many entries the window's document has in the session history, its frames' steps among them. */
uint32_t
bind_window_history_own(
	const struct bind_window *window)
{
	/* A document that told nothing has the one it was loaded at. */
	if (window->history_own == 0)
		return 1;
	return window->history_own;
}

/* Tells which of the document's entries in the session history is its current one, from 1, its frames' steps done among them. */
uint32_t
bind_window_history_at(
	const struct bind_window *window)
{
	/* A document that told nothing is at its first. */
	if (window->history_at == 0)
		return 1;
	return window->history_at;
}

/* Takes whether the window's document pushed an entry since the last look (1), else 0. */
int
bind_take_history_pushed(
	struct bind_window *window)
{
	int pushed;

	pushed = window->history_pushed;
	window->history_pushed = 0;
	return pushed;
}

/*
 * Takes the steps to another document the window's history.go() asked for (negative: back), or 0 for none; a
 * navigation that is asked for too wins, and the steps are dropped.
 */
int
bind_take_history_go(
	struct bind_window *window)
{
	int steps;

	steps = window->history_go;
	window->history_go = 0;
	if (window->top_navigation != NULL)
		return 0;
	return steps;
}

/*
 * Has a window's document, shown again, go to the entry of that number among its own (from 0), through its joint
 * hook as (5, entry).  An exception the prelude throws is its own.  Returns 0, or ENOMEM.
 */
int
bind_window_history_land(
	struct bind_window *window,
	uint32_t entry)
{
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	status = prelude_history_hook(window, 5, (double)entry, &returned);

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return status;
}

/*
 * Has a window's document, left for a new step of the history, drop the entries after its current one and the steps
 * after those done, through its joint hook as (6).  An exception the prelude throws is its own.  Returns 0, or ENOMEM.
 */
int
bind_window_history_leave(
	struct bind_window *window)
{
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	status = prelude_history_hook(window, 6, 0.0, &returned);

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return status;
}

/*
 * Tells how many entries of the session history a window's document has up to its current one, its frames' steps done
 * among them, through its joint hook as (7); 0 when it cannot tell.
 */
uint32_t
bind_window_history_kept(
	struct bind_window *window)
{
	vm_value returned;
	uint32_t kept;
	size_t mark;
	int status;
	int number;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* Asks the joint history hook for the entry count up to the current entry. */
	kept = 0U;
	status = prelude_history_hook(window, 7, 0.0, &returned);
	if (status == 0) {
		number = prelude_joint_number(returned, &kept);
		if (!number)
			kept = 0U;
	}

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	/* Reports the kept entry count, or zero when unavailable. */
	return kept;
}

/*
 * Tells whether the current entry of a window's document restores its scroll by hand (scrollRestoration 'manual'),
 * through its joint hook as (8); 0 when it cannot tell.
 */
int
bind_window_history_manual(
	struct bind_window *window)
{
	vm_value returned;
	size_t mark;
	int status;
	int manual;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	manual = 0;
	status = prelude_history_hook(window, 8, 0.0, &returned);
	if (status == 0)
		manual = vm_to_boolean(returned);

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return manual;
}

/*
 * Gives where the current entry of a window's document was scrolled when it was left for another (CSS pixels), through
 * its joint hook as (15).  Returns 1, or 0 when it was not left, is to go to its URL's fragment, or cannot tell.
 */
int
bind_window_history_place(
	struct bind_window *window,
	double *x,
	double *y)
{
	vm_value returned;
	double place[2];
	size_t mark;
	int axis;
	int number;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* Each axis; anything that is no number is no place. */
	for (axis = 0; axis < 2; axis++) {
		place[axis] = 0.0;
		status = prelude_history_hook(window, 15, (double)axis, &returned);
		number = 0;
		if (status == 0)
			number = vm_value_is_number(returned);
		if (!number) {
			vm_pin_leave(window->realm->heap, mark);
			return 0;
		}
		(void)vm_to_number(window->realm, returned, &place[axis]);
	}

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	/* Succeeded: the entry has a place. */
	*x = place[0];
	*y = place[1];
	return 1;
}

/* Gives back the number a ticket holds, once: a ticket of none, or one passed on, does nothing. */
void
bind_open_ticket_drop(
	struct bind_open_ticket *ticket)
{
	uint64_t number;

	/* Nothing held, or no way to give it back. */
	if (ticket == NULL || ticket->number == 0U || ticket->drop == NULL)
		return;

	/* The number leaves the ticket before it is given back, so that it is given back once. */
	number = ticket->number;
	ticket->number = 0U;
	ticket->drop(ticket->context, number);
}

/* Lets go of what a request for a new window holds. */
void
bind_open_request_release(
	struct bind_open_request *request)
{
	free(request->url);
	free(request->name);
	free(request->source);
	free(request->base);
	free(request->opener_origin);
	free(request->method);
	free(request->content_type);
	free(request->body);
	bind_open_ticket_drop(&request->ticket);
	memset(request, 0, sizeof(*request));
}

/* Copies text, or the empty string for NULL. */
static char *
prelude_copy_text(
	const char *text)
{
	return strdup(text != NULL ? text : "");
}

/*
 * Asks the program for a new window on behalf of a top-level window (the request is copied; a later request
 * replaces an earlier one not yet carried out).  A window that is gone, is being left, or is running its
 * beforeunload listeners opens nothing.
 */
int
bind_window_request_open(
	struct bind_window *window,
	struct bind_open_request *request)
{
	struct bind_open_request *copy;

	/* A window gone, or leaving, opens nothing. */
	if (window->detached || window->unloading || window->dismissal != 0)
		return 0;
	copy = calloc(1, sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	copy->url = prelude_copy_text(request->url);
	copy->name = prelude_copy_text(request->name);
	copy->source = prelude_copy_text(request->source);
	copy->base = prelude_copy_text(request->base != NULL && request->base[0] != '\0' ? request->base : "about:blank");
	copy->opener_origin = strdup(request->opener_origin != NULL ? request->opener_origin : "null");
	if (request->method != NULL) {
		copy->method = strdup(request->method);
		copy->content_type = prelude_copy_text(request->content_type);
		if (request->body_length != 0U) {
			copy->body = malloc(request->body_length);
			if (copy->body != NULL)
				memcpy(copy->body, request->body, request->body_length);
		}
		copy->body_length = request->body_length;
	}
	copy->sandbox = request->sandbox;
	copy->noopener = request->noopener;
	copy->popup = request->popup;
	copy->background = request->background;
	copy->width = request->width;
	copy->height = request->height;
	copy->referrer_policy = request->referrer_policy;
	if (copy->url == NULL || copy->name == NULL || copy->source == NULL || copy->base == NULL || copy->opener_origin == NULL ||
	    (request->method != NULL && (copy->method == NULL || copy->content_type == NULL)) ||
	    (request->body_length != 0U && copy->body == NULL)) {
		bind_open_request_release(copy);
		free(copy);
		return ENOMEM;
	}

	/* The request, which the program takes (bind_take_open). */
	if (window->open_request != NULL) {
		bind_open_request_release(window->open_request);
		free(window->open_request);
	}

	/* The number goes with the copy kept. */
	copy->ticket = request->ticket;
	request->ticket.number = 0U;
	window->open_request = copy;
	return 0;
}

/*
 * Takes the new window a top-level window's script asked for into *request (the caller releases it with
 * bind_open_request_release); returns whether there was one.
 */
int
bind_take_open(
	struct bind_window *window,
	struct bind_open_request *request)
{
	struct bind_open_request *held;

	/* Nothing asked. */
	if (window == NULL || window->open_request == NULL)
		return 0;

	/* The request, handed over. */
	held = window->open_request;
	window->open_request = NULL;
	*request = *held;
	free(held);
	return 1;
}

/* Sets (on) or clears whether the window runs the listeners of its beforeunload event, in which it opens no windows. */
void
bind_window_dismissal(
	struct bind_window *window,
	int on)
{
	if (on)
		window->dismissal++;
	else if (window->dismissal > 0)
		window->dismissal--;
}

/* The origin as the program's storage names it: a tuple's text, "file://" for the file profile, "null" for the rest. */
static const char *
prelude_origin_text(
	const struct bind_origin *origin)
{
	if (origin->kind == BIND_ORIGIN_FILE)
		return "file://";
	return origin->text;
}

/*
 * Fills what a request for a new window takes from the window asking: the location of the document it is made from
 * ("" for none), that document's origin, and the sandboxing flags the new window is born in (the asking window's
 * when its sandbox does not let popups escape, else none).  The caller frees source and opener_origin.
 */
int
bind_open_request_fill(
	struct bind_window *requester,
	struct bind_open_request *request)
{
	struct wb_buffer referrer;
	int status;

	/* The location of the document the request is made from. */
	wb_buffer_init(&referrer);
	status = bind_window_referrer_url(requester, &referrer);
	if (status != 0) {
		wb_buffer_release(&referrer);
		return status;
	}
	request->source = strdup(wb_buffer_string(&referrer));

	/* The location local files are judged from: the same, or for an opaque document (which sends no Referer) its own. */
	if (request->source != NULL && request->source[0] == '\0' && requester->document != NULL) {
		wb_buffer_clear(&referrer);
		if (bind_document_url(requester->document, 0, &referrer) == 0 && strncmp(wb_buffer_string(&referrer), "about:", 6U) != 0)
			request->base = strdup(wb_buffer_string(&referrer));
	}
	if (request->base == NULL && request->source != NULL)
		request->base = strdup(request->source[0] != '\0' ? request->source : "about:blank");
	wb_buffer_release(&referrer);
	request->opener_origin = strdup(prelude_origin_text(bind_window_origin(requester)));
	if (request->source == NULL || request->base == NULL || request->opener_origin == NULL) {
		free(request->source);
		free(request->base);
		free(request->opener_origin);
		request->source = NULL;
		request->base = NULL;
		request->opener_origin = NULL;
		return ENOMEM;
	}
	request->sandbox = (requester->sandbox & BIND_SANDBOX_ESCAPE) != 0U ? (requester->sandbox & BIND_SANDBOX_ALL) : 0U;
	return 0;
}

/* The top-level window of a window (itself when it is one), or NULL for one whose top is not reached. */
static struct bind_window *
prelude_top_window(
	struct vm_realm *realm,
	struct bind_window *window)
{
	struct bind_window *top;

	/* A top-level window has no top above it. */
	if (window->top_global == NULL)
		return window;
	if (bind_window_of_global(realm, vm_value_cell(window->top_global), &top) != 0)
		return NULL;
	return top;
}

/* Tells whether text of length bytes is the ASCII word, whatever the case of its letters. */
static int
prelude_word_is(
	const char *text,
	size_t length,
	const char *word)
{
	size_t index;
	char letter;

	if (strlen(word) != length)
		return 0;
	for (index = 0; index < length; index++) {
		letter = text[index];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter + ('a' - 'A'));
		if (letter != word[index])
			return 0;
	}
	return 1;
}

/* Tells whether a byte is ASCII white space (tab, line feed, form feed, carriage return, space). */
static int
prelude_space(
	char letter)
{
	return letter == ' ' || letter == '\t' || letter == '\n' || letter == '\f' || letter == '\r';
}

/* Tells whether a byte separates the names and values of a window.open() features string. */
static int
prelude_feature_separator(
	char letter)
{
	return prelude_space(letter) || letter == '=' || letter == ',';
}

/* The whole number a feature's value starts with (HTML's rules for parsing integers; 0 for one that starts with none, at most 1000000). */
static long
prelude_feature_number(
	const char *value,
	size_t length)
{
	size_t index;
	long number;
	int negative;

	index = 0;
	negative = 0;
	if (length != 0U && (value[0] == '-' || value[0] == '+')) {
		negative = value[0] == '-';
		index = 1;
	}
	number = 0;
	for (; index < length && value[index] >= '0' && value[index] <= '9'; index++) {
		number = number * 10L + (value[index] - '0');
		if (number > 1000000L)
			number = 1000000L;
	}
	return negative ? -number : number;
}

/* Tells whether a boolean feature's value is on: an empty one, "yes" and "true", or a number that is not 0. */
static int
prelude_feature_on(
	const char *value,
	size_t length)
{
	long number;

	if (length == 0U || prelude_word_is(value, length, "yes") || prelude_word_is(value, length, "true"))
		return 1;
	number = prelude_feature_number(value, length);
	return number != 0;
}

/* A size a feature asks for, in CSS pixels: 0 for one that asks for none. */
static unsigned
prelude_feature_size(
	const char *value,
	size_t length)
{
	long number;

	number = prelude_feature_number(value, length);
	return number > 0 ? (unsigned)number : 0U;
}

/*
 * HTML's "check if a popup window is requested" over what a features string names other than noopener and noreferrer
 * (which are taken out first): none named asks for none; "popup" says; else a window that lacks any of the parts of
 * a browser's usual window (location or toolbar, menubar, resizable, scrollbars, status) is a popup.  state is -1 for
 * a feature not named, else 0 or 1.
 */
static int
prelude_popup_requested(
	int named,
	const int *state)
{
	/* Nothing named asks for no popup. */
	if (!named)
		return 0;

	/* "popup" says it outright. */
	if (state[PRELUDE_FEATURE_POPUP] >= 0)
		return state[PRELUDE_FEATURE_POPUP];

	/* Each part of the usual window, absent unless named, but resizing, which a window has unless it says not. */
	if (state[PRELUDE_FEATURE_LOCATION] != 1 && state[PRELUDE_FEATURE_TOOLBAR] != 1)
		return 1;
	if (state[PRELUDE_FEATURE_MENUBAR] != 1)
		return 1;
	if (state[PRELUDE_FEATURE_RESIZABLE] == 0)
		return 1;
	if (state[PRELUDE_FEATURE_SCROLLBARS] != 1)
		return 1;
	if (state[PRELUDE_FEATURE_STATUS] != 1)
		return 1;
	return 0;
}

/*
 * Reads a link's rel (space separated link types) and a window.open() features string (tokenized as HTML does: a name
 * is divided from its value by white space and "=", entries by "," and white space; names are of either case, "innerwidth"
 * and "innerheight" being "width" and "height"; a name given again takes its last value) for noopener and noreferrer,
 * and for what the features ask of the window.  Either may be NULL.
 */
static void
prelude_open_tokens(
	const char *rel,
	const char *features,
	struct prelude_open_features *asked)
{
	static const char *const names[PRELUDE_FEATURE_COUNT] = { "popup", "location", "toolbar", "menubar", "resizable", "scrollbars", "status" };
	int state[PRELUDE_FEATURE_COUNT];
	const char *position;
	const char *name;
	const char *value;
	size_t length;
	size_t value_length;
	size_t index;
	int named;

	memset(asked, 0, sizeof(*asked));
	for (index = 0; index < PRELUDE_FEATURE_COUNT; index++)
		state[index] = -1;
	named = 0;

	/* The link types. */
	position = rel;
	while (position != NULL && *position != '\0') {
		while (prelude_space(*position))
			position++;
		name = position;
		while (*position != '\0' && !prelude_space(*position))
			position++;
		length = (size_t)(position - name);
		if (prelude_word_is(name, length, "noopener"))
			asked->noopener = 1;
		else if (prelude_word_is(name, length, "noreferrer"))
			asked->noreferrer = 1;
	}

	/* The features: each name with its value. */
	position = features;
	while (position != NULL && *position != '\0') {
		while (*position != '\0' && prelude_feature_separator(*position))
			position++;
		name = position;
		while (*position != '\0' && !prelude_feature_separator(*position))
			position++;
		length = (size_t)(position - name);

		/* Up to the "=", stopping at a "," or at the next name. */
		while (*position != '\0' && *position != '=') {
			if (*position == ',' || !prelude_feature_separator(*position))
				break;
			position++;
		}

		/* The value, after the separators up to a ",". */
		value = position;
		value_length = 0;
		if (*position != '\0' && prelude_feature_separator(*position)) {
			while (*position != '\0' && *position != ',' && prelude_feature_separator(*position))
				position++;
			value = position;
			while (*position != '\0' && !prelude_feature_separator(*position))
				position++;
			value_length = (size_t)(position - value);
		}
		if (length == 0U)
			continue;

		/* noopener and noreferrer are taken out; everything else counts for the popup check. */
		if (prelude_word_is(name, length, "noopener")) {
			asked->noopener = prelude_feature_on(value, value_length);
			continue;
		}
		if (prelude_word_is(name, length, "noreferrer")) {
			asked->noreferrer = prelude_feature_on(value, value_length);
			continue;
		}
		named = 1;
		if (prelude_word_is(name, length, "width") || prelude_word_is(name, length, "innerwidth"))
			asked->width = prelude_feature_size(value, value_length);
		if (prelude_word_is(name, length, "height") || prelude_word_is(name, length, "innerheight"))
			asked->height = prelude_feature_size(value, value_length);
		for (index = 0; index < PRELUDE_FEATURE_COUNT; index++) {
			if (prelude_word_is(name, length, names[index]))
				state[index] = prelude_feature_on(value, value_length);
		}
	}

	asked->popup = prelude_popup_requested(named, state);
}

/*
 * Whether a script's window.open() of this window is handed the window it
 * opens: a top-level window of the view's own agent, whose program opens
 * windows and whose view takes numbers from the registry.
 */
static int
prelude_opener_reaches(
	struct vm_realm *realm,
	struct bind_window *window)
{
	struct bind_window *top;
	uint64_t number;
	int opens;
	int status;

	/* A live top-level window of its own agent. */
	if (window == NULL || window->detached || window->remote_framed)
		return 0;
	top = prelude_top_window(realm, window);
	if (top != window)
		return 0;

	/* A program that opens windows, and a view that reserves their numbers. */
	if (window->host.window_opener == NULL || window->host.remote == NULL || window->host.remote->reserve == NULL)
		return 0;
	opens = window->host.window_opener(window->host.context);
	if (!opens)
		return 0;

	/* A view that may use the registry. */
	number = 0U;
	status = bind_opener_ask(window, BIND_OPENER_READ, 0U, NULL, &number);
	if (status != 0)
		return 0;

	/* Succeeded: the window reaches what it opens. */
	return 1;
}

/* openReach(rel, features): whether window.open() with them is handed the window it opens (no noopener or noreferrer). */
static int
prelude_open_reach(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct prelude_open_features asked;
	struct wb_buffer rel;
	struct wb_buffer features;
	struct bind_window *window;
	int rel_present;
	int features_present;
	int reaches;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The two strings. */
	*result = vm_value_boolean(0);
	window = bind_window_of(realm);
	wb_buffer_init(&rel);
	wb_buffer_init(&features);
	features_present = 0;
	status = prelude_utf8_argument(args, count, 0, &rel, &rel_present);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 1, &features, &features_present);
	if (status != 0)
		goto done;

	/* Either token takes the reach away. */
	prelude_open_tokens(rel_present ? wb_buffer_string(&rel) : NULL, features_present ? wb_buffer_string(&features) : NULL, &asked);
	if (!asked.noopener && !asked.noreferrer) {
		reaches = prelude_opener_reaches(realm, window);
		*result = vm_value_boolean(reaches);
	}

done:
	wb_buffer_release(&rel);
	wb_buffer_release(&features);
	return status;
}

/*
 * openWindow(url, name, script, rel, referrerPolicy, features, body, contentType, background, reach): asks the program
 * for a new top-level window that opens a URL (resolved already), named name ("" or _blank: none), for a link's or
 * form's request (script is false; rel is the link types, referrerPolicy the policy the element names) or
 * window.open() (script is true, with its features).  A body (a string or bytes, with its contentType) makes it a
 * POST.  background true asks for the window behind the page (the person's Control-click or middle click on a link).
 * reach true (of a script only) asks that the page be handed the window, where this window can reach what it opens;
 * a script's request that is not handed one opens only a window with no opener.  What the asking window's own state
 * gives (its document's location and origin, the sandbox the new window is born in) is not the script's to say.  A
 * frame of another agent asks through its parent's agent.  Reports the window handed to the page when it is reached,
 * else whether the request was made; a request refused before the activation is asked for, or with no live user's
 * activation, uses none up.  Once it is taken it is used up, even when no window comes of it.
 */
static int
prelude_open_window(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_open_request request;
	struct bind_window *window;
	struct bind_window *top;
	struct net_url parsed;
	struct wb_buffer location;
	struct wb_buffer name;
	struct wb_buffer rel;
	struct wb_buffer policy;
	struct wb_buffer features;
	struct wb_buffer body;
	struct wb_buffer content_type;
	int location_present;
	int name_present;
	int rel_present;
	int policy_present;
	int features_present;
	int body_present;
	int type_present;
	struct prelude_open_features asked;
	int noopener;
	int noreferrer;
	int blank;
	uint64_t number;
	int taken;
	int script;
	int reach;
	int refused;
	int status;
	int made;

	UNUSED_PARAMETER(this_value);

	/* Only a window that is still shown, and not being left, asks. */
	*result = vm_value_boolean(0);
	window = bind_window_of(realm);
	if (window == NULL || window->detached || window->unloading || window->dismissal != 0)
		return 0;
	top = prelude_top_window(realm, window);
	if (top == NULL || top->detached || top->unloading || top->dismissal != 0)
		return 0;

	/* The request's text. */
	memset(&request, 0, sizeof(request));
	wb_buffer_init(&location);
	wb_buffer_init(&name);
	wb_buffer_init(&rel);
	wb_buffer_init(&policy);
	wb_buffer_init(&features);
	wb_buffer_init(&body);
	wb_buffer_init(&content_type);
	refused = 0;
	made = 0;
	status = prelude_utf8_argument(args, count, 0, &location, &location_present);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 1, &name, &name_present);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 3, &rel, &rel_present);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 4, &policy, &policy_present);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 5, &features, &features_present);
	if (status == 0)
		status = prelude_body_argument(realm, args, count, 6, &body, &body_present);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 7, &content_type, &type_present);
	if (status != 0 || !location_present)
		goto done;
	script = js_argument(args, count, 2) == VM_VALUE_TRUE;
	reach = script && js_argument(args, count, 9) == VM_VALUE_TRUE;
	if (reach)
		reach = prelude_opener_reaches(realm, window);

	/* A script URL is run in the window it is for, which there is none. */
	status = net_url_parse(wb_buffer_string(&location), location.length, NULL, &parsed);
	if (status != 0) {
		status = 0;
		goto done;
	}
	if (parsed.scheme != NULL && strcmp(parsed.scheme, "javascript") == 0)
		refused = 1;
	net_url_release(&parsed);
	if (refused)
		goto done;

	/* The name: none, or _blank (whatever its case), is a new window of no name; it is kept as it is. */
	blank = !name_present || name.length == 0U || prelude_word_is(wb_buffer_string(&name), name.length, "_blank");
	prelude_open_tokens(rel_present ? wb_buffer_string(&rel) : NULL, features_present ? wb_buffer_string(&features) : NULL, &asked);
	noreferrer = asked.noreferrer;
	if (reach && (asked.noopener || noreferrer))
		reach = 0;
	noopener = asked.noopener || noreferrer || (blank && !reach);

	/* A script's window.open() is handed the window it opens only where this window reaches it; elsewhere only one with no opener opens. */
	if (script && !noopener && !reach)
		goto done;

	/* A POST: its body is the form's, and its content type has no line break. */
	if (body_present) {
		if (!type_present || content_type.length == 0U || strpbrk(wb_buffer_string(&content_type), "\r\n") != NULL)
			goto done;
	}

	/* The referrer policy: none for noreferrer, else the element's, else the document's. */
	request.referrer_policy = 0;
	if (noreferrer)
		request.referrer_policy = NET_REFERRER_NO_REFERRER;
	else if (policy_present)
		request.referrer_policy = net_referrer_policy_parse(wb_buffer_string(&policy), policy.length, NET_REFERRER_PARSE_TOKEN);
	if (request.referrer_policy == 0)
		request.referrer_policy = bind_window_referrer_policy(window);

	/* A number for a window the page is to reach, asked for while the activation is there and before it is used up. */
	if (reach) {
		taken = bind_window_activation_take(window, 0);
		if (!taken)
			goto done;
		status = window->host.remote->reserve(window->host.remote_context, window, &request.ticket);
		if (status != 0) {
			if (status != ENOMEM)
				status = 0;
			goto done;
		}
	}

	/* A user's activation lets a page open one window, and is used up whether or not the program opens it. */
	taken = bind_window_activation_take(window, 1);
	if (!taken)
		goto done;

	/* What the asking window gives. */
	status = bind_open_request_fill(window, &request);
	if (status != 0)
		goto done;
	request.url = (char *)wb_buffer_string(&location);
	request.name = (char *)(blank ? "" : wb_buffer_string(&name));
	request.noopener = noopener;
	request.background = js_argument(args, count, 8) == VM_VALUE_TRUE;

	/* What the features ask of the window: a link or a form, which has none, asks for no popup. */
	if (script) {
		request.popup = asked.popup;
		request.width = asked.width;
		request.height = asked.height;
	}
	if (body_present) {
		request.method = (char *)"POST";
		request.content_type = (char *)wb_buffer_string(&content_type);
		request.body = (unsigned char *)body.data;
		request.body_length = body.length;
	}

	/* A top-level window of another agent's frame hands it to the agent that holds the view, any other keeps it for the program. */
	number = request.ticket.number;
	if (top->remote_framed) {
		made = top->host.remote != NULL && top->host.remote->open != NULL;
		if (made)
			status = top->host.remote->open(top->host.remote_context, window, &request);
	} else {
		made = 1;
		status = bind_window_request_open(top, &request);
	}
	if (status == 0 && made) {
		*result = vm_value_boolean(1);

		/* The page reaches the window by its number, once the request that carries it is kept. */
		if (reach) {
			*result = vm_value_boolean(0);
			if (request.ticket.number == 0U)
				status = bind_opener_proxy(window, number, result);
			if (status == 0 && !vm_value_is_object(*result))
				*result = vm_value_boolean(0);
		}
	}
	free(request.source);
	free(request.base);
	free(request.opener_origin);

done:
	/* A number not passed on with the request is given back. */
	bind_open_ticket_drop(&request.ticket);
	wb_buffer_release(&location);
	wb_buffer_release(&name);
	wb_buffer_release(&rel);
	wb_buffer_release(&policy);
	wb_buffer_release(&features);
	wb_buffer_release(&body);
	wb_buffer_release(&content_type);

	/* A frame gone, or a local file it may not open, opens nothing and lets the script go on. */
	if (status == ENOENT || status == EACCES)
		return 0;

	/* Reports any other failure of the request. */
	return status;
}

/* canOpenWindow(): whether the program opens new windows (a page of a program that does not has its request open in place of the top-level document). */
static int
prelude_can_open_window(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The page's own answer, which a frame has from its page. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(window != NULL && !window->detached && window->host.window_opener != NULL && window->host.window_opener(window->host.context));
	return 0;
}

/* openerWindow(): the window of another view that opened this one, as this window sees it, or null. */
static int
prelude_opener_window(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t number;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window with no opener the registry tells of has null. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	number = 0U;
	status = bind_opener_ask(window, BIND_OPENER_READ, 0U, NULL, &number);
	if (status != 0 || number == 0U)
		return 0;

	/* The object of the window of that number, the same one each time. */
	status = bind_opener_proxy(window, number, result);
	if (status != 0)
		return status;

	/* Succeeded: the opener. */
	return 0;
}

/* openerLeave(what): the window lets go of its opener (0), or closes itself (1). */
static int
prelude_opener_leave(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t answer;
	double what;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Which of the two. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = vm_to_number(realm, js_argument(args, count, 0), &what);
	if (status != 0)
		return status;

	/* The opener tie ends; a window with none, or outside the registry, has nothing to end. */
	answer = 0U;
	if (what != 1.0) {
		(void)bind_opener_ask(window, BIND_OPENER_DISOWN, 0U, NULL, &answer);
		return 0;
	}

	/* The window asks to close; one that may not be closed says so on the console. */
	status = bind_opener_ask(window, BIND_OPENER_CLOSE, 0U, NULL, &answer);
	if (status == EACCES)
		bind_console(window, BIND_CONSOLE_WARN, BIND_UNCLOSABLE);

	/* Succeeded: asked. */
	return 0;
}

/* stopLoading(): aborts the loading of the window's document (the parse in progress) and its navigation to another one. */
static int
prelude_stop_loading(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window stops its own document's parse. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (window == NULL)
		return 0;

	/* A top-level window's navigation to another document goes too. */
	if (window->frame == NULL && !window->detached)
		prelude_stop_navigation(window);
	status = bind_window_stop_loading(window);
	return status;
}

/*
 * Gives up a top-level window's navigation: the request not handed over yet
 * and a form's submission planned are dropped here, and the program is told
 * to give up the load it may have started (bind_take_stop).
 */
static void
prelude_stop_navigation(
	struct bind_window *window)
{
	struct bind_post *post;
	char *location;
	char *rules;
	int replace;
	int policy;

	/* The request, if any, is taken and released. */
	location = bind_take_navigation(window, &replace, &policy, &post, &rules);
	free(location);
	free(rules);
	free(post);

	/* A submission still waiting for its task does not run, and the program hears of the stop. */
	window->planned_form = 0;
	window->top_stop = 1;
}

/*
 * planForm(w): a form's submission is planned for the window w, in place of one planned before; its task carries it
 * out only while it is still the planned one (planTake).  Gives its number (0: w is no live window).
 */
static int
prelude_plan_form(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	int error;

	UNUSED_PARAMETER(this_value);

	/* Only a live window is planned for. */
	*result = vm_value_number(0.0);
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	if (target == NULL || target->detached)
		return 0;

	/* A number no earlier plan of the window had (0 stands for none). */
	target->navigation_serial++;
	if (target->navigation_serial == 0)
		target->navigation_serial = 1;
	target->planned_form = target->navigation_serial;
	target->planned_from = bind_window_of(realm);

	/* Succeeded: the submission is the window's next navigation. */
	*result = vm_value_number((double)target->planned_form);
	return 0;
}

/* planTake(w, n): whether the submission numbered n is still the one planned for the window w; it is taken if so. */
static int
prelude_plan_take(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	double number;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The window and the number. */
	*result = vm_value_boolean(0);
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	error = vm_to_number(realm, js_argument(args, count, 1), &number);
	if (error != 0)
		return error;
	if (target == NULL || target->planned_form == 0 || (double)target->planned_form != number)
		return 0;

	/* Succeeded: its task carries it out now. */
	target->planned_form = 0;
	*result = vm_value_boolean(1);
	return 0;
}

/* loadEnded(): whether the window's load and its first pageshow have finished (a navigation before that replaces the current entry). */
static int
prelude_load_ended(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's flag. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(window->load_ended && !window->in_pageshow);
	return 0;
}

/* dropRefresh(accepted): a navigation leaves the document, or its loading stops: a refresh it waits to run goes, and before its load has finished, any it would still start. */
static int
prelude_drop_refresh(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);

	/* One accepted already waits; before the load has finished, one may still be read. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (vm_to_boolean(js_argument(args, count, 0)) || !window->load_ended)
		bind_window_drop_refresh(window);
	return 0;
}

/* refreshDropped(): whether the window's document no longer refreshes. */
static int
prelude_refresh_dropped(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's flag. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(window->refresh_dropped);
	return 0;
}

/*
 * navigatorLocal(): whether the document of the window whose script started the running navigation (this window's own,
 * outside a navigation entry) is a local file, an initial blank one judged by the base it took from its parent.
 */
static int
prelude_navigator_local(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer url;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Another window's script: its URL, kept for as long as the entry runs. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(0);
	if (window->navigation_depth != 0U && window->navigator_url != NULL) {
		*result = vm_value_boolean(strncmp(window->navigator_url, "file:", 5) == 0);
		return 0;
	}

	/* This window's own document. */
	if (window->document == NULL)
		return 0;
	wb_buffer_init(&url);
	status = bind_document_url(window->document, 1, &url);
	if (status == 0)
		*result = vm_value_boolean(strncmp(wb_buffer_string(&url), "file:", 5) == 0);
	wb_buffer_release(&url);
	return status;
}

/* fullyActive(): whether the window's document is the active one of a connected frame or of the top-level view (not a removed frame's). */
static int
prelude_fully_active(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window that was detached with its removed frame is not. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(!window->detached && !window->unloading);
	return 0;
}

/* storedCloner(): the copy of a value to be stored, which the window keeps from the structured clone; undefined without one. */
static int
prelude_stored_cloner(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's, when its structured clone is installed. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (window->stored_clone != NULL)
		*result = vm_value_cell(window->stored_clone);

	/* Succeeded: the function or undefined. */
	return 0;
}

/* initialBlank(): whether the window is a frame still on its initial about:blank document (no resource was loaded into it). */
static int
prelude_initial_blank(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int blank;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A top-level window has its page's resource; a frame without a loaded resource is blank, unless a navigation to about:blank left another document. */
	window = bind_window_of(realm);
	blank = (window->parent_global != NULL || window->frame != NULL) && window->document->resource_url == NULL && !window->document->blank_navigated;
	*result = vm_value_boolean(blank);
	return 0;
}

/* colorScheme(): the view's color scheme, "light" or "dark" (matchMedia's prefers-color-scheme). */
static int
prelude_color_scheme(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *scheme;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's scheme as its keyword. */
	window = bind_window_of(realm);
	if (window->dark) {
		scheme = vm_string_from_utf8(realm->heap, "dark", 4);
	} else {
		scheme = vm_string_from_utf8(realm->heap, "light", 5);
	}
	if (scheme == NULL)
		return ENOMEM;

	/* Succeeded: the keyword. */
	*result = vm_value_cell(scheme);
	return 0;
}

/* timeZone(): the IANA identifier of the system's zone ("Asia/Tokyo"), or undefined when none is known. */
static int
prelude_time_zone(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	char zone[WB_OS_ZONE_ID_MAX + 1U];
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* No identifier is no failure of the call: the script falls back. */
	error = wb_os_zone_id(zone, sizeof(zone));
	if (error != 0) {
		*result = VM_VALUE_UNDEFINED;
		return 0;
	}
	return bind_string(realm, zone, result);
}

/* language(): the user's language as a tag ("ja", "en-US"), which Intl takes for its default locale. */
static int
prelude_language(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return bind_string(realm, net_language(), result);
}

/* intlData(language): the locale data of a language ("en", "ja") as a new object, or undefined when there is none. */
static int
prelude_intl_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer language;
	const struct prelude_intl *entry;
	size_t index;
	int present;
	int status;
	int differs;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The language, looked up among the files. */
	wb_buffer_init(&language);
	status = prelude_utf8_argument(args, count, 0, &language, &present);
	if (status != 0) {
		wb_buffer_release(&language);
		return status;
	}
	entry = NULL;
	for (index = 0; present && index < sizeof(prelude_intl_files) / sizeof(prelude_intl_files[0]); index++) {
		differs = strcmp(wb_buffer_string(&language), prelude_intl_files[index].language);
		if (differs == 0) {
			entry = &prelude_intl_files[index];
			break;
		}
	}
	wb_buffer_release(&language);
	if (entry == NULL)
		return 0;

	return prelude_run_data(realm, entry->pieces, entry->count, result);
}

/*
 * collate(a, b, strength, caseFirst, language, flags): the order of two
 * strings as -1, 0 or 1 (base/collate.h; flags bit 0 is numeric, bit 1
 * ignorePunctuation).
 */
static int
prelude_collate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_collate_options options;
	struct wb_units left;
	struct wb_units right;
	vm_value left_value;
	vm_value right_value;
	unsigned strength;
	unsigned case_first;
	unsigned language;
	unsigned flags;
	int order;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(0);

	/* The settings, which the prelude made. */
	status = prelude_collate_setting(realm, args, count, 2, WB_COLLATE_VARIANT, &strength);
	if (status == 0)
		status = prelude_collate_setting(realm, args, count, 3, WB_COLLATE_CASE_LOWER, &case_first);
	if (status == 0)
		status = prelude_collate_setting(realm, args, count, 4, WB_COLLATE_GERMAN_SEARCH, &language);
	if (status == 0)
		status = prelude_collate_setting(realm, args, count, 5, 3U, &flags);
	if (status != 0)
		return status;
	options.strength = (enum wb_collate_strength)strength;
	options.case_first = (enum wb_collate_case)case_first;
	options.language = (enum wb_collate_language)language;
	options.numeric = (int)(flags & 1U);
	options.ignore_punctuation = (int)((flags >> 1) & 1U);

	/* The units of both strings (the prelude converted the values already), copied out of the heap. */
	left_value = js_argument(args, count, 0);
	right_value = js_argument(args, count, 1);
	if (!vm_value_is_string(left_value) || !vm_value_is_string(right_value))
		return 0;
	wb_units_init(&left);
	wb_units_init(&right);
	status = vm_text_append_units(vm_text_of(left_value), &left);
	if (status == 0)
		status = vm_text_append_units(vm_text_of(right_value), &right);

	/* Their order. */
	order = 0;
	if (status == 0)
		status = wb_collate(left.data, left.length, right.data, right.length, &options, &order);
	wb_units_release(&left);
	wb_units_release(&right);
	if (status != 0)
		return status;

	/* Succeeded: -1, 0 or 1. */
	*result = vm_value_int32(order);
	return 0;
}

/*
 * segmentEnds(string, offset, kind, limit): the ends of the segments of a
 * string from the boundary at offset on, at most limit of them, each as
 * end * 2 + 1 for a word of letters, digits or ideographs and for a line's
 * part that a line break ends, and end * 2 otherwise (text/segment.h; kind
 * 0 is grapheme, 1 word, 2 sentence, 3 line).
 */
static int
prelude_segment_ends(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	const uint16_t *units;
	struct wb_units copy;
	vm_value string;
	vm_value ends[PRELUDE_SEGMENTS_MAX];
	size_t length;
	size_t offset;
	double offset_number;
	double limit_number;
	unsigned kind;
	unsigned found;
	int word_like;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The arguments, which the prelude made. */
	status = vm_to_number(realm, js_argument(args, count, 1), &offset_number);
	if (status == 0)
		status = prelude_collate_setting(realm, args, count, 2, TEXT_SEGMENT_LINE, &kind);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 3), &limit_number);
	if (status != 0)
		return status;
	string = js_argument(args, count, 0);
	if (!vm_value_is_string(string) || !(offset_number >= 0) || !(limit_number >= 0))
		return EINVAL;
	if (limit_number > PRELUDE_SEGMENTS_MAX)
		limit_number = PRELUDE_SEGMENTS_MAX;

	/* The units of the string: its own when it has them, else a copy.  Nothing collects until the array is made. */
	text = vm_text_of(string);
	length = vm_text_length(text);
	wb_units_init(&copy);
	if (vm_text_wide(text)) {
		units = vm_text_units(text);
	} else {
		status = vm_text_append_units(text, &copy);
		if (status != 0) {
			wb_units_release(&copy);
			return status;
		}
		units = copy.data;
	}

	/* The boundaries one after another. */
	offset = 0;
	if (offset_number < (double)length)
		offset = (size_t)offset_number;
	else
		offset = length;
	found = 0;
	while (offset < length && found < (unsigned)limit_number) {
		offset = text_segment_end(units, length, offset, (enum text_segment_kind)kind, &word_like);
		ends[found] = vm_value_number((double)offset * 2.0 + (double)word_like);
		found++;
	}
	wb_units_release(&copy);

	/* The array of them, numbers, which are no cells. */
	status = js_builtin_array(realm, ends, found, result);
	if (status != 0)
		return status;

	/* Succeeded: the boundaries. */
	return 0;
}

/* Reads one of collate's settings, a whole number up to maximum (anything else is 0). */
static int
prelude_collate_setting(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	unsigned maximum,
	unsigned *setting)
{
	double number;
	int status;

	/* The number the prelude passed. */
	status = vm_to_number(realm, js_argument(args, count, index), &number);
	if (status != 0)
		return status;

	/* Within its range. */
	*setting = 0;
	if (number >= 0.0 && number <= (double)maximum)
		*setting = (unsigned)number;
	return 0;
}

/* zoneData(): the table of the named time zones as a new object. */
static int
prelude_zone_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return prelude_run_data(realm, prelude_intl_zones, sizeof(prelude_intl_zones) / sizeof(prelude_intl_zones[0]), result);
}

/* Evaluates an object literal of data held in pieces of C text. */
static int
prelude_run_data(
	struct vm_realm *realm,
	const struct prelude_piece *pieces,
	size_t count,
	vm_value *result)
{
	struct vm_string *source;
	char *text;
	size_t size;
	size_t index;
	int status;

	/* The heap keeps the compiled code of a file, which each realm runs without parsing the text again. */
	status = js_builtin_run_kept(realm, pieces, result);
	if (status != ENOENT)
		return status;

	/* The pieces joined, for the engine reads the source as one text. */
	size = 0;
	for (index = 0; index < count; index++)
		size += pieces[index].size;
	text = malloc(size + 1U);
	if (text == NULL)
		return ENOMEM;
	size = 0;
	for (index = 0; index < count; index++) {
		memcpy(text + size, pieces[index].text, pieces[index].size);
		size += pieces[index].size;
	}
	source = vm_string_fixed_utf8(realm->heap, text, size);
	free(text);
	if (source == NULL)
		return ENOMEM;
	status = js_builtin_evaluate_keep(realm, pieces, source, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the data is evaluated. */
	return 0;
}

/* frameElement(): the frame element this window is in, or null; unlike the window's own property it works while the window is being made. */
static int
prelude_frame_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A top-level or retired window has none. */
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	if (window->frame == NULL)
		return 0;

	/* The element's wrapper. */
	status = bind_wrap(window, &window->frame->node, result);
	if (status != 0)
		return status;

	/* Succeeded: the frame element. */
	return 0;
}

/* eventTrusted(event): whether the browser itself fired the event (not a page's dispatchEvent of one it made); false for any other value. */
static int
prelude_event_trusted(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	event = bind_event_of(js_argument(args, count, 0));
	*result = vm_value_boolean(event != NULL && event->trusted);
	return 0;
}

/* eventUninitialize(event): leaves an event the prelude has just made as createEvent leaves its events, uninitialized until a legacy initializer runs. */
static int
prelude_event_uninitialize(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* An event that is being dispatched keeps its flag; any other value is left alone. */
	event = bind_event_of(js_argument(args, count, 0));
	if (event != NULL && !event->dispatching)
		event->initialized = 0;
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Appends the base URL of a document (the first HTML <base href> against its URL, or the URL), serialized; about:blank for no document. */
static int
prelude_document_base_text(
	struct dom_document *document,
	struct wb_buffer *text)
{
	struct net_url url;
	int status;

	/* The base, as the document's URL reflection finds it; about:blank when there is none. */
	status = 0;
	if (document != NULL) {
		memset(&url, 0, sizeof(url));
		status = bind_reflection_base(document, &url);
		if (status == 0) {
			status = net_url_serialize(&url, 0, text);
			net_url_release(&url);
		}
	}
	if (document == NULL || (status != 0 && status != ENOMEM)) {
		wb_buffer_clear(text);
		status = wb_buffer_append_string(text, "about:blank");
	}
	return status;
}

/* documentBase(node): the base URL of a node's document (the first HTML <base href> against its URL, or the URL), serialized; about:blank for a value that is no node. */
static int
prelude_document_base(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_document *document;
	struct wb_buffer text;
	struct vm_string *string;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The node's document. */
	node = bind_node_of(js_argument(args, count, 0));
	document = NULL;
	if (node != NULL && node->type == DOM_DOCUMENT)
		document = (struct dom_document *)node;
	else if (node != NULL)
		document = node->document;

	/* Its base URL. */
	wb_buffer_init(&text);
	status = prelude_document_base_text(document, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* The script string copies the bytes before the buffer goes. */
	string = vm_string_from_utf8(realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the base URL. */
	*result = vm_value_cell(string);
	return 0;
}

/*
 * navigatorBase(): the base URL of the document of the window whose script started the running navigation entry, when
 * that is another window's (Location's URLs are read against the base of the script that set them), serialized; null
 * outside an entry, for this window's own script, and for a window that went.
 */
static int
prelude_navigator_base(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_window *navigator;
	struct wb_buffer text;
	struct vm_string *string;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only another window's script has a base of its own. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	navigator = window->navigation_depth != 0U ? window->navigator : NULL;
	if (navigator == NULL || navigator == window || navigator->detached || navigator->document == NULL)
		return 0;

	/* Its document's base URL. */
	wb_buffer_init(&text);
	status = prelude_document_base_text(navigator->document, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* The script string copies the bytes before the buffer goes. */
	string = vm_string_from_utf8(realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the navigator's base URL. */
	*result = vm_value_cell(string);
	return 0;
}

/* scrollToFragment(fragment, mark): scrolls to the element the fragment names, or with mark only makes it the document's target; whether one was found. */
static int
prelude_scroll_fragment(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer fragment;
	int present;
	int found;
	int mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The fragment as UTF-8. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(0);
	wb_buffer_init(&fragment);
	status = prelude_utf8_argument(args, count, 0, &fragment, &present);
	if (status != 0 || !present) {
		wb_buffer_release(&fragment);
		return status;
	}

	/* The target alone, or the target revealed and scrolled to. */
	mark = 0;
	if (count > 1U)
		mark = vm_to_boolean(args[1]);
	found = 0;
	if (window->document != NULL && mark)
		status = bind_mark_fragment(window, &fragment, &found);
	else if (window->document != NULL)
		status = bind_scroll_to_fragment(window, &fragment, 0, &found);
	wb_buffer_release(&fragment);
	if (status != 0)
		return status;

	/* Succeeded: whether the fragment named an element. */
	*result = vm_value_boolean(found);
	return 0;
}

/*
 * Dispatches an event the browser fires (it is trusted) at a target: the type the event must have is the string a caller passed, or
 * (when ascii is not NULL) that text.  Whether no listener canceled it is the result.  The caller, which gives its
 * cover, uses no cell of its own after it that is in no root or pin.
 */
static int
prelude_fire_event(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value target,
	vm_value event_value,
	vm_value type,
	const char *ascii,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_listeners *listeners;
	struct bind_event *event;
	int matches;
	int canceled;
	int status;

	/* The target must be able to have listeners. */
	window = bind_window_of(realm);
	status = bind_listeners_of(window, target, 0, &listeners);
	if (status == EINVAL)
		return bind_throw_illegal(realm);
	if (status != 0)
		return status;

	/* The event, which must not be in a dispatch already. */
	event = bind_event_of(event_value);
	if (event == NULL)
		return vm_throw_type_error(realm, "fire: parameter 2 is not of type 'Event'.");
	if (event->dispatching || !event->initialized)
		return bind_throw_dom(realm, "InvalidStateError", "The event is uninitialized or already being dispatched.");

	/*
	 * A page can reach the constructor that made the event (it can change the prototype of an interface object), so the
	 * event must be of an interface the browser fires from here and of the type the caller names: never a UI event.
	 */
	if (ascii != NULL)
		matches = vm_string_equal_ascii(event->type, ascii);
	else
		matches = vm_value_is_string(type) && vm_string_equal(event->type, (struct vm_string *)vm_value_as_cell(type));
	if (!matches)
		return vm_throw_type_error(realm, "fire: the event is not of the type the browser fires.");
	if (event->interface != BIND_EVENT && event->interface != BIND_ERROR_EVENT && event->interface != BIND_SUBMIT_EVENT &&
	    event->interface != BIND_MESSAGE_EVENT)
		return vm_throw_type_error(realm, "fire: the event is not of an interface the browser fires.");

	/* The browser's event is trusted. */
	event->trusted = 1;
	status = bind_dispatch_covered(cover, window, target, event_value, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: true unless a listener canceled it. */
	*result = vm_value_boolean(!canceled);
	return 0;
}

/* Fires an event the prelude made, as fire does, for the browser itself; whether a listener canceled it. */
int
bind_prelude_fire(
	struct vm_realm *realm,
	vm_value target,
	vm_value event,
	const char *type,
	int *canceled)
{
	vm_value kept;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &kept);

	/* The event, checked as one of the prelude's. */
	kept = VM_VALUE_TRUE;
	status = prelude_fire_event(VM_COVER_NONE, realm, target, event, VM_VALUE_UNDEFINED, type, &kept);
	*canceled = kept == VM_VALUE_FALSE;

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/* fire(target, event, type): dispatches an event the browser fires (it is trusted) of that type; whether no listener canceled it. */
static int
prelude_fire(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The dispatch, after which nothing here uses a cell. */
	cover = vm_cover_native(realm, prelude_fire);
	status = prelude_fire_event(cover, realm, js_argument(args, count, 0), js_argument(args, count, 1), js_argument(args, count, 2), NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: whether no listener canceled it. */
	return 0;
}

/* pressExtends(node): whether a press with shift is moving the focus to this node. */
static int
prelude_press_extends(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	int extends;

	UNUSED_PARAMETER(this_value);

	/* A window whose host keeps no presses has none that extends. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(0);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || window->host.press_extends == NULL)
		return 0;

	/* Succeeded: what the page says. */
	extends = window->host.press_extends(window->host.context, node);
	*result = vm_value_boolean(extends);
	return 0;
}

/*
 * caretRect(node, offset): the caret's [x, y, height, width] in the viewport at a boundary point, or null when the
 * page has none.  In a vertical line the caret lies across it, with a width and no height.
 */
static int
prelude_caret_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	vm_value array;
	struct bind_rect rect;
	double scroll_x;
	double scroll_y;
	double offset;
	double part[4];
	int index;
	struct vm_object *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || window->host.caret_rect == NULL)
		return 0;
	status = vm_to_number(realm, js_argument(args, count, 1), &offset);
	if (status != 0)
		return status;
	if (!(offset >= 0.0) || offset > 4294967295.0)
		return 0;
	memset(&rect, 0, sizeof(rect));
	if (!window->host.caret_rect(window->host.context, node, (uint32_t)offset, 0, &rect))
		return 0;
	bind_window_scroll(window, &scroll_x, &scroll_y);
	part[0] = rect.x - scroll_x;
	part[1] = rect.y - scroll_y;
	part[2] = rect.height;
	part[3] = rect.width;
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	for (index = 0; index < 4; index++) {
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(index), vm_value_number(part[index]), VM_PROPERTY_DEFAULT);
		if (status != 0)
			return status;
	}
	*result = array;
	return 0;
}

/*
 * positionAt(root, x, y): the boundary point nearest a point of the viewport, as [node, offset], or null when the
 * document has no line there.  The root (a node, or null for the page's own document) tells the document, whose
 * viewport the point is in, and limits the boxes looked at; a document as the root is all of its boxes.
 */
static int
prelude_position_at(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *root;
	struct dom_node *node;
	vm_value parts[2];
	double x;
	double y;
	uint32_t offset;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	if (window->host.position_at == NULL)
		return 0;

	/* The root is a node or null; the point is a pair of numbers. */
	root = bind_node_of(js_argument(args, count, 0));
	status = vm_to_number(realm, js_argument(args, count, 1), &x);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 2), &y);
	if (status != 0)
		return status;
	node = NULL;
	offset = 0;
	if (!window->host.position_at(window->host.context, root, x, y, &node, &offset) || node == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	parts[0] = VM_VALUE_UNDEFINED;
	parts[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 2U);

	/* Succeeded: the node and the offset in it. */
	status = bind_wrap(window, node, &parts[0]);
	if (status != 0)
		return status;
	parts[1] = vm_value_number((double)offset);
	return js_builtin_array(realm, parts, 2, result);
}

/*
 * textRects(node, start, end): the rectangles in the viewport of the part [start, end) of a text node's data, one for
 * each line, as a flat array of [x, y, width, height] for each; null when the text has none.
 */
static int
prelude_text_rects(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct bind_rect local[64];
	struct bind_rect *rects;
	struct bind_rect *grown;
	vm_value small[256];
	vm_value *parts;
	double scroll_x;
	double scroll_y;
	double start;
	double end;
	size_t capacity;
	size_t found;
	size_t index;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || window->host.text_rects == NULL)
		return 0;
	status = vm_to_number(realm, js_argument(args, count, 1), &start);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 2), &end);
	if (status != 0)
		return status;
	if (!(start >= 0.0) || !(end > start) || end > 4294967295.0)
		return 0;

	/* The rectangles, asked for again with twice the room while the room is full. */
	rects = local;
	capacity = sizeof(local) / sizeof(local[0]);
	found = 0;
	while (window->host.text_rects(window->host.context, node, (uint32_t)start, (uint32_t)end, rects, capacity, &found) &&
	    found == capacity && capacity < PRELUDE_RECTS_MAX) {
		grown = realloc(rects == local ? NULL : rects, capacity * 2U * sizeof(*rects));
		if (grown == NULL) {
			if (rects != local)
				free(rects);
			return ENOMEM;
		}
		rects = grown;
		capacity *= 2U;
		found = 0;
	}
	if (found == 0) {
		if (rects != local)
			free(rects);
		return 0;
	}

	/* Four numbers for each rectangle, on the heap when that is more than a few (numbers are not cells, so the collector has nothing to keep). */
	parts = small;
	if (found > sizeof(small) / sizeof(small[0]) / 4U) {
		parts = found <= SIZE_MAX / 4U / sizeof(*parts) ? malloc(found * 4U * sizeof(*parts)) : NULL;
		if (parts == NULL) {
			if (rects != local)
				free(rects);
			return ENOMEM;
		}
	}

	/* The page's places less the scroll. */
	bind_window_scroll(window, &scroll_x, &scroll_y);
	for (index = 0; index < found; index++) {
		parts[index * 4U] = vm_value_number(rects[index].x - scroll_x);
		parts[index * 4U + 1U] = vm_value_number(rects[index].y - scroll_y);
		parts[index * 4U + 2U] = vm_value_number(rects[index].width);
		parts[index * 4U + 3U] = vm_value_number(rects[index].height);
	}
	if (rects != local)
		free(rects);

	/* Succeeded: the numbers, four for each line. */
	status = js_builtin_array(realm, parts, (uint32_t)(found * 4U), result);
	if (parts != small)
		free(parts);
	return status;
}

/* rectList(array): a DOMRectList of the DOMRects an array holds, in the array's order. */
static int
prelude_rect_list(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_pin_vector pin;
	vm_value array;
	vm_value item;
	vm_value length_value;
	vm_value *rects;
	double length;
	size_t filled;
	uint32_t number;
	uint32_t index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &length_value);

	/* The array and its length. */
	if (!vm_value_is_object(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "rectList: parameter 1 is not an array.");
	array = vm_value_cell(vm_object_of(js_argument(args, count, 0)));
	status = vm_get(realm, array, vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &length_value);
	if (status != 0)
		return status;
	status = vm_to_number(realm, length_value, &length);
	if (status != 0)
		return status;
	if (!(length >= 0.0) || length > 1048576.0)
		return vm_throw_type_error(realm, "rectList: parameter 1 is not an array.");
	number = (uint32_t)length;

	/* Its entries, pinned while getters run and while the DOMRectList is created. */
	rects = malloc((number == 0U ? 1U : number) * sizeof(*rects));
	if (rects == NULL)
		return ENOMEM;
	filled = 0U;
	vm_pin_vector(realm->heap, &pin, &rects, &filled);
	status = 0;
	for (index = 0; index < number; index++) {
		status = vm_get(realm, array, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			break;
		rects[filled] = item;
		filled++;
	}

	/* Succeeded: the list. */
	if (status == 0)
		status = bind_rect_list_create(realm, rects, number, result);
	filled = 0U;
	free(rects);
	return status;
}

/*
 * reportAsDocument(error): reports an error the browser found while it read the document (a custom element constructor's
 * wrong result), as one of the document's own, with the message shown.
 */
static int
prelude_report_as_document(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	/* The parser keeps no place for the element, so the document's first one is given. */
	bind_report_exception_at(window, js_argument(args, count, 0), 1U, 1U);

	/* Succeeded: the error was reported. */
	return 0;
}

/* setCustomParseHook(function): the function the page's parser calls to build a custom element (bind_custom_parsed). */
static int
prelude_set_custom_parse_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);

	/* Only a function can build elements. */
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setCustomParseHook: parameter 1 is not a function.");

	/* Succeeded: the window keeps it (its trace marks it). */
	window = bind_window_of(realm);
	window->custom_parse_hook = vm_value_as_cell(hook);
	return 0;
}

/* setHyperlinkFollower(function): the function bind_follow_hyperlink calls with a clicked link. */
static int
prelude_set_follower(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value follower;

	UNUSED_PARAMETER(this_value);

	/* Only a function can follow links. */
	*result = VM_VALUE_UNDEFINED;
	follower = js_argument(args, count, 0);
	if (!vm_value_is_callable(follower))
		return vm_throw_type_error(realm, "setHyperlinkFollower: parameter 1 is not a function.");

	/* Succeeded: the window keeps it (its trace marks it). */
	window = bind_window_of(realm);
	window->follow_hyperlink = vm_value_as_cell(follower);
	return 0;
}

/*
 * registry(candidate): the WeakMap the preludes of all the windows of a top-level window's tree keep the state of their
 * objects in, so that a function of one window's prelude finds the state of another window's object (one browser's
 * functions work on the objects of all its frames): the top-level window's, which is candidate when it has none yet (its
 * prelude runs before any of its frames' does).  A window whose top-level window is not found (or is of another heap)
 * keeps its own.
 */
static int
prelude_registry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *top;
	vm_value candidate;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The window whose tree it serves. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	status = bind_prelude_joint_top(realm, window, &top);
	if (status != 0)
		return status;
	if (top == NULL || top->realm->heap != realm->heap)
		top = window;

	/* The first one given is kept (the window's trace marks it). */
	if (top->prelude_registry == NULL) {
		candidate = js_argument(args, count, 0);
		is_object = vm_value_is_object(candidate);
		if (!is_object)
			return vm_throw_type_error(realm, "registry: parameter 1 is not an object.");
		top->prelude_registry = vm_value_as_cell(candidate);
	}

	/* Succeeded: the registry. */
	*result = vm_value_cell(top->prelude_registry);
	return 0;
}

/* brandPlatform(object, name): marks a prelude-constructed platform object with its interface name. */
static int
prelude_brand_platform(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* Stamps the object with the platform kind and interface name atom. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_platform_brand_value(realm->heap, js_argument(args, count, 0), js_argument(args, count, 1));
	if (status != 0)
		return status;

	/* Succeeded: the object is branded. */
	return 0;
}

/*
 * slot(name): the slot of that name, as { get(object), put(object, record) }:
 * the state a platform object of the prelude keeps, one record to an object.
 * The key is a private name of the heap, which no script sees as a property of
 * the object, and every realm of the heap has the same key by the same name, so
 * that a member of one window's interface finds the record of another's object.
 */
static int
prelude_slot(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *made;
	vm_value symbol;
	vm_value slot;
	size_t mark;
	int is_string;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The name is a string of the prelude's. */
	*result = VM_VALUE_UNDEFINED;
	is_string = vm_value_is_string(js_argument(args, count, 0));
	if (!is_string)
		return vm_throw_type_error(realm, "slot: parameter 1 is not a string.");

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &symbol);
	vm_pin_local(realm->heap, &slot);

	/* The private name the records of this slot are keyed by. */
	status = prelude_slot_key(realm, js_argument(args, count, 0), &symbol);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The slot's object, which no page is given. */
	made = vm_object_create(realm->heap, NULL);
	if (made == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	slot = vm_value_cell(made);

	/* Its two functions, each holding the name. */
	status = prelude_slot_function(realm, slot, "get", 1, prelude_slot_get, symbol);
	if (status == 0)
		status = prelude_slot_function(realm, slot, "put", 2, prelude_slot_put, symbol);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the slot. */
	*result = slot;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds the heap's private name of a slot, made the first time it is asked for.
 * symbol is a slot the caller has pinned.
 */
static int
prelude_slot_key(
	struct vm_realm *realm,
	vm_value name,
	vm_value *symbol)
{
	struct vm_property property;
	struct vm_symbol *made;
	struct vm_object *table;
	vm_value names;
	vm_value key;
	int found;
	int status;

	/* The name as a property key, which is never moved. */
	status = vm_to_key(realm, name, &key);
	if (status != 0)
		return status;

	/* The heap's table of names, made with its first name. */
	names = vm_private_names(realm->heap);
	if (names == VM_VALUE_UNDEFINED) {
		table = vm_object_create(realm->heap, NULL);
		if (table == NULL)
			return ENOMEM;
		names = vm_value_cell(table);
		vm_set_private_names(realm->heap, names);
	}

	/* The name the table has already. */
	found = vm_object_get_own(realm->heap, vm_object_of(names), key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		return status;
	}
	if (found) {
		*symbol = *property.value;
		return 0;
	}

	/* A new private name, kept by the table from here on. */
	made = vm_symbol_create(realm->heap, key);
	if (made == NULL)
		return ENOMEM;
	made->private_name = 1;
	*symbol = vm_value_cell(made);
	names = vm_private_names(realm->heap);
	status = vm_object_define(realm->heap, vm_object_of(names), key, *symbol, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the new name. */
	return 0;
}

/* Puts on a slot's object one of its functions, which holds the slot's private name. */
static int
prelude_slot_function(
	struct vm_realm *realm,
	vm_value slot,
	const char *name,
	unsigned length,
	vm_native native,
	vm_value symbol)
{
	struct vm_function *function;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &slot);
	vm_pin_argument(realm->heap, &symbol);

	/* The function, with the name in its data. */
	status = js_builtin_function(realm, name, length, native, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	function->data = symbol;
	vm_heap_barrier_value(realm->heap, &function->object.cell, symbol);
	status = js_builtin_value(realm, vm_object_of(slot), name, vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the slot's object has the function. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* get(object): the record a slot's object has, or undefined (no object, or none put). */
static int
prelude_slot_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_property property;
	vm_value key;
	vm_value object;
	int is_object;
	int found;

	UNUSED_PARAMETER(this_value);

	/* The name of the slot, read before anything could call another function. */
	key = js_builtin_callee(realm)->data;

	/* Only an object has a record. */
	*result = VM_VALUE_UNDEFINED;
	object = js_argument(args, count, 0);
	is_object = vm_value_is_object(object);
	if (!is_object)
		return 0;

	/* The object's own, never a prototype's. */
	found = vm_object_get_own_ordinary(vm_object_of(object), key, &property);
	if (found)
		*result = *property.value;

	/* Succeeded: the record, or undefined. */
	return 0;
}

/* put(object, record): gives the object its record of the slot. */
static int
prelude_slot_put(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value key;
	vm_value object;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The name of the slot, read before anything could call another function. */
	key = js_builtin_callee(realm)->data;

	/* Only an object can keep one. */
	*result = VM_VALUE_UNDEFINED;
	object = js_argument(args, count, 0);
	is_object = vm_value_is_object(object);
	if (!is_object)
		return vm_throw_type_error(realm, "slot: parameter 1 is not an object.");

	/* A member no key of the object lists. */
	status = vm_object_define(realm->heap, vm_object_of(object), key, js_argument(args, count, 1), VM_PROPERTY_WRITABLE);
	if (status != 0)
		return status;

	/* Succeeded: the object has the record. */
	return 0;
}

/*
 * method(f): makes f, an ordinary function of the prelude, a method (vm_function_make_method), as the accessors of the
 * browser's own interfaces are: it cannot be used with new and has no prototype property.  Any other value is left as it is.
 */
static int
prelude_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value f;
	int callable;

	UNUSED_PARAMETER(this_value);

	/* A function of bytecode (a proxy is callable but is not one). */
	*result = VM_VALUE_UNDEFINED;
	f = js_argument(args, count, 0);
	callable = vm_value_is_callable(f);
	if (!callable || (vm_object_of(f))->kind != VM_KIND_FUNCTION)
		return 0;

	/* Succeeded when it is made a method (or left as it is). */
	return vm_function_make_method(realm->heap, vm_function_of(f));
}

/*
 * publish(object, isConstructor): makes the members of an interface object or
 * of its prototype enumerable (a class's methods and accessors are not): the
 * configurable properties with string keys, but not those of the prelude's
 * own state (a name that starts with _), an interface object's length, name
 * and prototype, or a prototype's constructor.  A value that is not an object
 * is left alone.
 */
static int
prelude_publish(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct prelude_publish publish;
	vm_value object;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an object has members to publish. */
	*result = VM_VALUE_UNDEFINED;
	object = js_argument(args, count, 0);
	is_object = vm_value_is_object(object);
	if (!is_object)
		return 0;

	/* Which names are not members, by the kind of the object. */
	publish.constructor = vm_to_boolean(js_argument(args, count, 1));
	publish.length_key = vm_common_key_get(realm->heap, VM_COMMON_KEY_LENGTH);
	publish.name_key = vm_common_key_get(realm->heap, VM_COMMON_KEY_NAME);
	publish.prototype_key = vm_common_key_get(realm->heap, VM_COMMON_KEY_PROTOTYPE);
	publish.constructor_key = vm_common_key_get(realm->heap, VM_COMMON_KEY_CONSTRUCTOR);

	/* All the changes are made at once. */
	status = vm_object_map_attributes(realm->heap, vm_object_of(object), prelude_publish_attributes, &publish);
	if (status != 0)
		return status;

	/* Succeeded: the members are enumerable. */
	return 0;
}

/* Gives a property's attributes as a published member has them: enumerable, when it is configurable and a member. */
static uint32_t
prelude_publish_attributes(
	void *context,
	vm_value key,
	uint32_t attributes)
{
	const struct prelude_publish *publish;
	const struct vm_string *name;
	int is_string;
	int is_index;

	/* What is fixed, or enumerable already, stays as it is. */
	publish = context;
	if ((attributes & VM_PROPERTY_CONFIGURABLE) == 0U ||
	    (attributes & VM_PROPERTY_ENUMERABLE) != 0U)
		return attributes;

	/* A symbol is no member; a string or an index is a string key. */
	is_string = vm_value_is_string(key);
	is_index = vm_value_is_int32(key);
	if (!is_string && !is_index)
		return attributes;

	/* The prelude's own state starts with _. */
	if (is_string) {
		name = (const struct vm_string *)vm_value_as_cell(key);
		if (name->length != 0U && vm_string_at(name, 0U) == '_')
			return attributes;
	}

	/* The names every interface object or prototype has are not members. */
	if (publish->constructor) {
		if (key == publish->length_key ||
		    key == publish->name_key ||
		    key == publish->prototype_key)
			return attributes;
	} else if (key == publish->constructor_key) {
		return attributes;
	}

	/* A member: enumerable. */
	return attributes | VM_PROPERTY_ENUMERABLE;
}

/*
 * define(object, key, descriptor): Object.defineProperty(object, key,
 * descriptor), but the getter and setter of an accessor are methods (they
 * cannot be constructed) and those with no name of their own are named
 * "get KEY" and "set KEY", as the browser's own accessors are.  An operation
 * (prelude_define_operation) is a method too.
 */
static int
prelude_define(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_descriptor descriptor;
	struct vm_cell *key_root;
	vm_value target;
	vm_value key;
	int is_object;
	int is_cell;
	int done;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &descriptor.getter);
	vm_pin_local(realm->heap, &descriptor.setter);
	vm_pin_local(realm->heap, &descriptor.value);
	vm_pin_local(realm->heap, &key);
	vm_pin_local(realm->heap, &target);

	/* The object, then the key. */
	*result = VM_VALUE_UNDEFINED;
	target = js_argument(args, count, 0);
	is_object = vm_value_is_object(target);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Object.defineProperty called on non-object");
		return status;
	}
	status = vm_to_key(realm, js_argument(args, count, 1), &key);
	if (status != 0)
		return status;

	/* A new key is held while the descriptor's getters run. */
	key_root = NULL;
	is_cell = vm_value_is_cell(key);
	if (is_cell)
		key_root = vm_value_as_cell(key);
	status = vm_heap_add_root(realm->heap, &key_root);
	if (status != 0)
		return status;

	/* The descriptor, whose values are held while the accessors are named and the property is defined. */
	status = vm_to_property_descriptor(realm, js_argument(args, count, 2), &descriptor);
	if (status != 0)
		goto cleanup;
	status = vm_heap_add_tracer(realm->heap, prelude_trace_descriptor, &descriptor);
	if (status != 0)
		goto cleanup;

	/* The accessors are named before the property takes them. */
	if ((descriptor.has & VM_HAS_GET) != 0U)
		status = prelude_name_accessor(realm, descriptor.getter, "get", "get ", key);
	if (status == 0 && (descriptor.has & VM_HAS_SET) != 0U)
		status = prelude_name_accessor(realm, descriptor.setter, "set", "set ", key);
	if (status == 0 && (descriptor.has & VM_HAS_VALUE) != 0U)
		status = prelude_define_operation(realm, descriptor.value, key);

	/* The definition, which must be allowed. */
	done = 0;
	if (status == 0)
		status = vm_define_own_property(realm, vm_object_of(target), key, &descriptor, &done);
	if (status == 0 && !done)
		status = vm_throw_type_error(realm, "Cannot redefine property");
	vm_heap_remove_tracer(realm->heap, prelude_trace_descriptor, &descriptor);

cleanup:
	/* The key no longer crosses a getter. */
	vm_heap_remove_root(realm->heap, &key_root);
	if (status != 0)
		return status;

	/* Succeeded: the object. */
	*result = target;
	return 0;
}

/*
 * Makes a function that is the value of a property an operation of the web
 * platform, which cannot be constructed and has no prototype property.  An
 * interface object (a name that starts with a capital letter), a prototype's
 * constructor and the prelude's own state (a name that starts with _) stay
 * as they are, as does a value that is no function of the browser's code.
 */
static int
prelude_define_operation(
	struct vm_realm *realm,
	vm_value value,
	vm_value key)
{
	const struct vm_string *name;
	vm_value constructor_key;
	uint32_t first;
	int callable;
	int is_string;

	/* Only a function object is changed (a callable Proxy is left as it is). */
	callable = vm_value_is_callable(value);
	if (!callable || vm_object_of(value)->kind != VM_KIND_FUNCTION)
		return 0;

	/* The names whose functions stay as they are. */
	is_string = vm_value_is_string(key);
	if (is_string) {
		constructor_key = vm_common_key_get(realm->heap, VM_COMMON_KEY_CONSTRUCTOR);
		if (key == constructor_key)
			return 0;
		name = (const struct vm_string *)vm_value_as_cell(key);
		first = name->length != 0U ? vm_string_at(name, 0U) : 0U;
		if (first == '_' || (first >= 'A' && first <= 'Z'))
			return 0;
	}

	/* Succeeded when it is made a method (or left as it is). */
	return vm_function_make_method(realm->heap, vm_function_of(value));
}

/*
 * Makes an accessor function a method and gives it the name "PREFIX KEY" when
 * its name is empty, the key, or the bare which ("get" or "set"), as a
 * function expression written in a descriptor is.  A value that is no
 * function, and a symbol key, leave the name.
 */
static int
prelude_name_accessor(
	struct vm_realm *realm,
	vm_value accessor,
	const char *which,
	const char *prefix,
	vm_value key)
{
	struct vm_function *function;
	vm_value object;
	const struct vm_text *name;
	vm_value key_name;
	vm_value head;
	vm_value joined;
	struct vm_property property;
	vm_value name_key;
	int callable;
	int is_string;
	int is_index;
	int found;
	int same;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &key);
	vm_pin_local(realm->heap, &name_key);
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &key_name);
	vm_pin_local(realm->heap, &head);
	vm_pin_local(realm->heap, &joined);

	/* Only a function object is changed (a callable Proxy is left as it is). */
	callable = vm_value_is_callable(accessor);
	if (!callable)
		return vm_pin_return(realm->heap, mark, 0);
	object = vm_value_cell(vm_object_of(accessor));
	if (vm_object_of(object)->kind != VM_KIND_FUNCTION)
		return vm_pin_return(realm->heap, mark, 0);

	/* It is a method, as the browser's own accessors are. */
	function = (struct vm_function *)vm_object_of(object);
	status = vm_function_make_method(realm->heap, function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A symbol gives no name. */
	is_string = vm_value_is_string(key);
	is_index = vm_value_is_int32(key);
	if (!is_string && !is_index)
		return vm_pin_return(realm->heap, mark, 0);
	status = vm_value_to_string(realm, key, &key_name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A name of its own (an empty name counts as none) is kept unless it is one of the defaults. */
	name_key = vm_common_key_get(realm->heap, VM_COMMON_KEY_NAME);
	found = vm_object_get_own_ordinary(vm_object_of(object), name_key, &property);
	if (found < 0) {
		status = -found;
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A name that cannot be changed, or added, stays as it is. */
	if (found == 0 && (vm_object_now(vm_object_of(object))->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U)
		return vm_pin_return(realm->heap, mark, 0);
	if (found > 0) {
		if ((property.attributes & VM_PROPERTY_CONFIGURABLE) == 0U)
			return vm_pin_return(realm->heap, mark, 0);
		if ((property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
			return vm_pin_return(realm->heap, mark, 0);
		is_string = vm_value_is_string(*property.value);
		if (!is_string)
			return vm_pin_return(realm->heap, mark, 0);

		/* The default names: empty, "get" or "set", or the key. */
		name = vm_text_of(*property.value);
		same = vm_text_equal_ascii(name, which);
		if (vm_text_length(name) != 0U && !same) {
			same = vm_text_equal(name, vm_text_of(key_name));
			if (!same)
				return vm_pin_return(realm->heap, mark, 0);
		}
	}

	/* The new name is the prefix and the key. */
	status = vm_string_new_latin1(realm->heap, (const unsigned char *)prefix, strlen(prefix), &head);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_string_new_concat(realm->heap, head, key_name, &joined);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_object_define(realm->heap, vm_object_of(object), name_key, joined, VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the accessor is named. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Visits the values of the descriptor define holds. */
static void
prelude_trace_descriptor(
	struct vm_heap *heap,
	void *context)
{
	struct vm_descriptor *descriptor;

	/* Only the fields present hold values. */
	descriptor = context;
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		vm_heap_visit_value(heap, &descriptor->value);
	if ((descriptor->has & VM_HAS_GET) != 0U)
		vm_heap_visit_value(heap, &descriptor->getter);
	if ((descriptor->has & VM_HAS_SET) != 0U)
		vm_heap_visit_value(heap, &descriptor->setter);
}

/*
 * adoptChildren(from, to): every function of the global object whose
 * prototype is from (an interface object made from that one), but not to
 * itself, takes to as its prototype.
 */
static int
prelude_adopt_children(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value global;
	vm_value from;
	vm_value to;
	struct vm_object *child;
	vm_value *keys;
	uint32_t *slots;
	uint32_t *attributes;
	vm_value from_value;
	vm_value to_value;
	vm_value value;
	uint32_t properties;
	uint32_t index;
	int is_from;
	int is_to;
	int callable;
	int done;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &from);
	vm_pin_local(realm->heap, &global);
	vm_pin_local(realm->heap, &to);

	/* The two interface objects. */
	*result = VM_VALUE_UNDEFINED;
	from_value = js_argument(args, count, 0);
	to_value = js_argument(args, count, 1);
	is_from = vm_value_is_object(from_value);
	is_to = vm_value_is_object(to_value);
	if (!is_from || !is_to)
		return 0;
	from = vm_value_cell(vm_object_of(from_value));
	to = vm_value_cell(vm_object_of(to_value));

	/* The global object's properties, listed before any prototype changes (which changes none of them). */
	global = vm_value_cell(realm->global);
	properties = vm_shape_count(vm_object_now(vm_object_of(global))->shape);
	keys = calloc(properties + 1U, sizeof(*keys));
	slots = calloc(properties + 1U, sizeof(*slots));
	attributes = calloc(properties + 1U, sizeof(*attributes));
	if (keys == NULL ||
	    slots == NULL ||
	    attributes == NULL) {
		free(keys);
		free(slots);
		free(attributes);
		return ENOMEM;
	}
	vm_shape_keys(vm_object_now(vm_object_of(global))->shape, keys, slots, attributes);

	/* Each function whose prototype is from takes to instead; a value made later is not yet a function and is passed over. */
	status = 0;
	for (index = 0; status == 0 && index < properties; index++) {
		if ((attributes[index] & VM_PROPERTY_ACCESSOR) != 0U)
			continue;
		value = *vm_object_slot(vm_object_of(global), slots[index]);
		callable = vm_value_is_callable(value);
		if (!callable)
			continue;
		child = vm_object_of(value);
		if (vm_same_object_at(child, vm_object_of(to)) || !vm_same_object_at(vm_object_prototype(child), vm_object_of(from)))
			continue;
		status = vm_set_prototype(realm, child, vm_object_of(to), &done);
	}

	/* The lists are no longer needed. */
	free(keys);
	free(slots);
	free(attributes);
	if (status != 0)
		return status;

	/* Succeeded: the interface objects made from from inherit from to. */
	return 0;
}

/* elementTarget(element, submitter): the target the element's activation names (bind_element_target), or null. */
static int
prelude_element_target(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *other;
	struct vm_string *target;
	int blank;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	other = bind_node_of(js_argument(args, count, 1));
	if (other != NULL && other->type != DOM_ELEMENT)
		other = NULL;
	target = bind_element_target((struct dom_element *)node, (struct dom_element *)other, &blank);
	if (blank)
		return bind_string(realm, "_blank", result);
	if (target != NULL)
		*result = vm_value_cell(target);
	return 0;
}

/*
 * formQuery(form, pairs): the entries of a form (an array of [name, value] strings) as the query of its submission,
 * "name=value" joined with "&", each name and value serialized as application/x-www-form-urlencoded in the encoding
 * the form is submitted in (accept-charset, else its document's).  A value that is not a form throws a TypeError.
 */
static int
prelude_form_query(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	vm_value list;
	vm_value pair;
	struct vm_string *string;
	struct wb_buffer query;
	struct wb_units units;
	struct wb_units scratch;
	vm_value length_value;
	vm_value item;
	double length;
	size_t index;
	int encoding;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a form has an encoding to submit in. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT || ((struct dom_element *)node)->tag != DOM_TAG_FORM)
		return vm_throw_type_error(realm, "formQuery: parameter 1 is not a form.");
	encoding = dom_form_encoding((struct dom_element *)node);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &length_value);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &pair);

	/* The pairs. */
	if (!vm_value_is_object(js_argument(args, count, 1)))
		return vm_throw_type_error(realm, "formQuery: parameter 2 is not an array.");
	list = vm_value_cell(vm_object_of(js_argument(args, count, 1)));
	status = vm_get(realm, list, vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &length_value);
	if (status != 0)
		return status;
	status = vm_to_number(realm, length_value, &length);
	if (status != 0)
		return status;

	/* Each pair, name=value. */
	wb_buffer_init(&query);
	wb_units_init(&units);
	wb_units_init(&scratch);
	status = 0;
	for (index = 0; index < (size_t)length && status == 0; index++) {
		status = vm_get(realm, list, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			break;
		if (!vm_value_is_object(item)) {
			status = vm_throw_type_error(realm, "formQuery: an entry is not an array.");
			break;
		}
		pair = vm_value_cell(vm_object_of(item));

		/* The separator, and the name. */
		if (query.length != 0)
			status = wb_buffer_append_byte(&query, '&');
		if (status == 0)
			status = vm_get(realm, pair, vm_value_int32(0), &item);
		if (status == 0)
			status = prelude_form_units(realm, item, &units);
		if (status == 0)
			status = prelude_form_newlines(&units, &scratch);
		if (status == 0)
			status = wb_encoding_form_urlencode(encoding, units.data, units.length, &query);

		/* The equals sign, and the value. */
		if (status == 0)
			status = wb_buffer_append_byte(&query, '=');
		if (status == 0)
			status = vm_get(realm, pair, vm_value_int32(1), &item);
		if (status == 0)
			status = prelude_form_units(realm, item, &units);
		if (status == 0)
			status = prelude_form_newlines(&units, &scratch);
		if (status == 0)
			status = wb_encoding_form_urlencode(encoding, units.data, units.length, &query);
	}
	wb_units_release(&scratch);
	wb_units_release(&units);
	if (status != 0) {
		wb_buffer_release(&query);
		return status;
	}

	/* Succeeded: the query is ASCII. */
	string = vm_string_from_utf8(realm->heap, query.data == NULL ? "" : (const char *)query.data, query.length);
	wb_buffer_release(&query);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/* controlDisabled(element): whether a form control is disabled, by its own attribute or by a disabled fieldset around it outside that fieldset's first legend. */
static int
prelude_control_disabled(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int disabled;

	UNUSED_PARAMETER(this_value);

	/* Only an element can be disabled. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "controlDisabled: parameter 1 is not an element.");

	/* Succeeded: whether it is disabled. */
	disabled = dom_element_disabled((const struct dom_element *)node);
	*result = vm_value_boolean(disabled);
	return 0;
}

/* textareaWrapValue(element): returns a textarea's submission value, inserting line feeds at visual soft wraps when wrap is hard. */
static int
prelude_textarea_wrap_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_element *element;
	struct vm_string *wrap;
	struct wb_units units;
	uint16_t unit;
	size_t index;
	int kind;
	int is_hard;
	int connected;
	int wrapped;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an HTML textarea element is accepted. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "textareaWrapValue: parameter 1 is not an element.");
	element = (struct dom_element *)node;
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_TEXTAREA)
		return vm_throw_type_error(realm, "textareaWrapValue: parameter 1 is not a textarea.");

	/* Checks whether the wrap content attribute is ASCII case-insensitively "hard". */
	is_hard = 0;
	wrap = dom_attribute_ascii(element, "wrap");
	if (wrap != NULL && wrap->length == 4) {
		is_hard = 1;
		for (index = 0; index < 4; index++) {
			unit = vm_string_at(wrap, index);
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit - 'A' + 'a');
			if (unit != (uint16_t)(unsigned char)"hard"[index]) {
				is_hard = 0;
				break;
			}
		}
	}

	/* Only wrap=hard textareas connected to a laid-out page consult layout. */
	wb_units_init(&units);
	wrapped = 0;
	status = 0;
	connected = dom_is_connected(&element->node);
	window = bind_window_of(realm);
	if (is_hard && connected && window != NULL && window->host.textarea_wrapped_value != NULL)
		status = window->host.textarea_wrapped_value(window->host.context, element, &units, &wrapped);

	/* Falls back to the normalized unwrapped value when not hard-wrapped or without a box. */
	if (status == 0 && !wrapped)
		status = dom_control_value(element, &units);

	/* Converts the resulting UTF-16 units into a script string. */
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the submission value is returned to the entry list builder. */
	return 0;
}

/* imageWanted(value): whether the value is an HTML <img>; one that waits to come near the viewport (loading=lazy) does not wait any more. */
static int
prelude_image_wanted(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Anything else is none. */
	*result = VM_VALUE_FALSE;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || !dom_element_is(node, DOM_NS_HTML, DOM_TAG_IMG))
		return 0;

	/* Succeeded: the next look at its state starts its load. */
	((struct dom_element *)node)->image_lazy_released = 1;
	*result = VM_VALUE_TRUE;
	return 0;
}

/* controlText(element): the value a form control holds as its own, as it was typed and before any sanitization ('' while it follows its default). */
static int
prelude_control_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_node *node;

	UNUSED_PARAMETER(this_value);

	/* Only an element has a control. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "controlText: parameter 1 is not an element.");

	/* Succeeded: the dirty value, or nothing. */
	element = (struct dom_element *)node;
	if (element->control == NULL || !element->control->dirty)
		return bind_string(realm, "", result);
	return bind_units(realm, element->control->value.data, element->control->value.length, result);
}

/* controlSetCustomError(element, custom): keeps whether setCustomValidity gave the control a message, which :valid and :invalid read. */
static int
prelude_control_set_custom_error(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int custom;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an element has a control. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "controlSetCustomError: parameter 1 is not an element.");

	/* Succeeded: the control keeps whether it has a message. */
	custom = vm_to_boolean(js_argument(args, count, 1));
	status = dom_control_set_custom_error((struct dom_element *)node, custom);
	*result = VM_VALUE_UNDEFINED;
	return status;
}

/* controlUserEdited(element): whether the user's edit made the control's value last (a value a script gave and a reset take that back), as tooLong and tooShort ask. */
static int
prelude_control_user_edited(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct dom_element *element;
	const struct dom_node *node;
	int edited;

	UNUSED_PARAMETER(this_value);

	/* Only an element has a control. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "controlUserEdited: parameter 1 is not an element.");

	/* Succeeded: a control that has no state yet was not edited. */
	element = (const struct dom_element *)node;
	edited = element->control != NULL && element->control->user_edited;
	*result = vm_value_boolean(edited);
	return 0;
}

/* controlStepMismatch(element): whether a number, date or time input's value is between its steps, as :invalid decides it. */
static int
prelude_control_step_mismatch(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	unsigned flags;
	unsigned unknown;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an element has a control. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "controlStepMismatch: parameter 1 is not an element.");

	/* The flags the style engine reads. */
	status = dom_control_validity((struct dom_element *)node, &flags, &unknown);
	if (status != 0)
		return status;

	/* Succeeded: whether the step is missed. */
	*result = vm_value_boolean((flags & DOM_VALIDITY_STEP_MISMATCH) != 0U);
	return 0;
}

/* controlDatetimePartial(element): whether a date or time input's fields are filled only in part, or name no date. */
static int
prelude_control_datetime_partial(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int partial;

	UNUSED_PARAMETER(this_value);

	/* Only an element has a control. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "controlDatetimePartial: parameter 1 is not an element.");

	/* Succeeded: what the fields hold, as :invalid decides it. */
	partial = dom_datetime_partial((const struct dom_element *)node);
	*result = vm_value_boolean(partial);
	return 0;
}

/* The form a native's argument is (NULL for anything else). */
static struct dom_element *
prelude_form_argument(
	vm_value value)
{
	struct dom_node *node;

	node = bind_node_of(value);
	if (node == NULL || node->type != DOM_ELEMENT || ((struct dom_element *)node)->tag != DOM_TAG_FORM)
		return NULL;
	return (struct dom_element *)node;
}

/*
 * fireFormData(form, event): dispatches the formdata event of a form whose entry list is being constructed, with the form marked
 * for exactly that time; whether no listener canceled it.  The mark is taken off here whatever the dispatch returns, because a
 * script the browser stops runs no catch or finally clause of the page's own.
 */
static int
prelude_fire_form_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *form;
	int marked;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a form has an entry list. */
	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "fireFormData: parameter 1 is not a form.");

	/* The mark as it was, set for the dispatch and put back after it. */
	marked = form->constructing_entry_list;
	form->constructing_entry_list = 1;
	status = prelude_fire_event(VM_COVER_NONE, realm, js_argument(args, count, 0), js_argument(args, count, 1), VM_VALUE_UNDEFINED, "formdata", result);
	form->constructing_entry_list = marked;
	return status;
}

/* entryListBusy(form): whether the form's entry list is being constructed (its submission does nothing then). */
static int
prelude_entry_list_busy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *form;

	UNUSED_PARAMETER(this_value);

	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "entryListBusy: parameter 1 is not a form.");
	*result = vm_value_boolean(form->constructing_entry_list);
	return 0;
}

/* formCharset(form): the name of the encoding the form is submitted in (accept-charset, else its document's), for a hidden control named _charset_. */
static int
prelude_form_charset(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *form;
	struct vm_string *string;
	const char *name;

	UNUSED_PARAMETER(this_value);

	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "formCharset: parameter 1 is not a form.");
	name = wb_encoding_name(dom_form_encoding(form));
	string = vm_string_from_utf8(realm->heap, name, strlen(name));
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/*
 * formBytes(form, text): the bytes of text in the encoding the form is
 * submitted in (accept-charset, else its document's), a character it cannot
 * hold as "&#N;"; a multipart or text/plain submission's body is made of
 * them.
 */
static int
prelude_form_bytes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const unsigned char none[1] = { 0 };
	struct dom_element *form;
	struct wb_units units;
	struct wb_buffer bytes;
	const unsigned char *data;
	int encoding;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a form has an encoding to submit in. */
	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "formBytes: parameter 1 is not a form.");
	encoding = dom_form_encoding(form);

	/* The text in that encoding, as a Uint8Array. */
	wb_units_init(&units);
	wb_buffer_init(&bytes);
	status = prelude_form_units(realm, js_argument(args, count, 1), &units);
	if (status == 0)
		status = wb_encoding_encode(encoding, units.data, units.length, &bytes);
	data = bytes.data;
	if (data == NULL)
		data = none;
	if (status == 0)
		status = js_typed_uint8_from(realm, data, bytes.length, result);
	wb_buffer_release(&bytes);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the bytes are the result. */
	return 0;
}

/*
 * formActionAllowed(form, url): whether the policies of the form's document
 * (their form-action) let it be sent to url; a violation is told to that
 * document.  A form whose document has no window of its own answers to this
 * window's policies.  false refuses; true allows; a string allows and is the
 * rules that the send's redirects are asked of (sendForm).
 */
static int
prelude_form_action_allowed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct dom_element *form;
	struct vm_string *string;
	struct vm_string *text;
	struct wb_buffer url;
	struct wb_buffer rules;
	int allowed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The window whose policies govern the form. */
	*result = VM_VALUE_FALSE;
	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "formActionAllowed: parameter 1 is not a form.");
	window = form->node.document->view;
	if (window == NULL || window->detached)
		window = bind_window_of(realm);

	/* The URL it is sent to, asked of them. */
	status = bind_to_string(realm, js_argument(args, count, 1), &string);
	if (status != 0)
		return status;
	wb_buffer_init(&url);
	status = vm_string_to_utf8(string, &url);
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_FORM;
	request.url = wb_buffer_string(&url);
	allowed = 0;

	/* The check reads the URL up to a NUL byte only, so a URL holding one is not sent. */
	if (status == 0 && strlen(request.url) == url.length)
		status = bind_csp_check(window, &request, &allowed, NULL);

	/* The rules its redirects are asked of, when it may be sent and a policy has a form-action. */
	wb_buffer_init(&rules);
	if (status == 0 && allowed)
		status = bind_csp_form_rules(window, request.url, &rules);
	wb_buffer_release(&url);
	text = NULL;
	if (status == 0 && rules.length != 0) {
		text = vm_string_from_utf8(realm->heap, wb_buffer_string(&rules), rules.length);
		if (text == NULL)
			status = ENOMEM;
	}
	wb_buffer_release(&rules);
	if (status != 0)
		return status;

	/* Succeeded: what the policies decided, and the rules that go with it. */
	*result = vm_value_boolean(allowed);
	if (text != NULL)
		*result = vm_value_cell(text);
	return 0;
}

/*
 * sendForm(form, rules, url, send): calls send as the window of the form's
 * document (its incumbent, so that what send navigates carries that window's
 * origin and referrer), with the rules that a navigation to url carries meanwhile
 * (rules not a string: none).
 */
static int
prelude_send_form(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_incumbent_saved saved;
	struct bind_window *window;
	struct dom_element *form;
	struct wb_buffer rules;
	struct wb_buffer url;
	struct vm_cell *kept;
	vm_value returned;
	char *outer_rules;
	char *outer_url;
	char *rules_copy;
	char *url_copy;
	int present;
	int given;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The window whose form it is, chosen as formActionAllowed chooses it. */
	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "sendForm: parameter 1 is not a form.");
	window = form->node.document->view;
	if (window == NULL || window->detached)
		window = bind_window_of(realm);

	/* Both texts, copied before the send runs. */
	rules_copy = NULL;
	url_copy = NULL;
	wb_buffer_init(&rules);
	wb_buffer_init(&url);
	present = 0;
	status = 0;
	if (vm_value_is_string(js_argument(args, count, 1)))
		status = prelude_utf8_argument(args, count, 1, &rules, &present);
	if (status == 0 && present)
		status = prelude_utf8_argument(args, count, 2, &url, &given);
	if (status == 0 && present) {
		rules_copy = strdup(wb_buffer_string(&rules));
		url_copy = strdup(wb_buffer_string(&url));
		if (rules_copy == NULL || url_copy == NULL)
			status = ENOMEM;
	}
	wb_buffer_release(&rules);
	wb_buffer_release(&url);

	/* The window stays while the send runs, though the page's own script may let go of it. */
	kept = &window->realm->cell;
	if (status == 0)
		status = vm_heap_add_root(realm->heap, &kept);
	if (status != 0) {
		free(rules_copy);
		free(url_copy);
		return status;
	}
	outer_rules = window->form_rules;
	outer_url = window->form_rules_url;
	window->form_rules = rules_copy;
	window->form_rules_url = url_copy;

	vm_incumbent_enter(realm->heap, window->realm, &saved);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &returned);

	status = vm_call(realm, js_argument(args, count, 3), VM_VALUE_UNDEFINED, NULL, 0, &returned);

	vm_incumbent_leave(realm->heap, &saved);

	/* The rules go from the window they were put on, however the send ended, and those of a send around this one come back. */
	free(window->form_rules);
	free(window->form_rules_url);
	window->form_rules = outer_rules;
	window->form_rules_url = outer_url;
	vm_heap_remove_root(realm->heap, &kept);
	return status;
}

/*
 * The window whose script a navigation through another window asks as (its
 * incumbent, as a proxy's location chooses it): what a form posts is put on it
 * and taken from it.
 */
static struct bind_window *
prelude_post_window(
	struct vm_realm *realm)
{
	struct bind_window *window;

	/* The incumbent, or the calling window where that one has no document. */
	window = bind_window_incumbent(realm);
	if (window->document == NULL)
		window = bind_window_of(realm);
	return window;
}

/*
 * postThrough(body, type, url, navigate): calls navigate, which points a window
 * of another origin at url, with what a form posts there; the first navigation to
 * url that the call makes takes it.  Gives whether navigate was called (not with a
 * body that is no form's).
 */
static int
prelude_post_through(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_post *post;
	struct bind_post *outer_post;
	struct wb_buffer url;
	struct vm_cell *kept;
	vm_value returned;
	char *outer_url;
	char *url_copy;
	int present;
	int refused;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(0);

	/* The window whose script the navigation asks as. */
	window = prelude_post_window(realm);

	/* The body and URL, copied before anything runs. */
	status = prelude_post_argument(realm, args, count, 0, &post, &refused);
	if (status != 0 || post == NULL)
		return status;
	url_copy = NULL;
	wb_buffer_init(&url);
	status = prelude_utf8_argument(args, count, 2, &url, &present);
	if (status == 0 && present) {
		url_copy = strdup(wb_buffer_string(&url));
		if (url_copy == NULL)
			status = ENOMEM;
	}
	wb_buffer_release(&url);
	kept = &window->realm->cell;
	if (status == 0 && url_copy != NULL)
		status = vm_heap_add_root(realm->heap, &kept);
	if (status != 0 || url_copy == NULL) {
		free(post);
		free(url_copy);
		return status;
	}
	outer_post = window->form_post;
	outer_url = window->form_post_url;
	window->form_post = post;
	window->form_post_url = url_copy;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &returned);

	*result = vm_value_boolean(1);
	status = vm_call(realm, js_argument(args, count, 3), VM_VALUE_UNDEFINED, NULL, 0, &returned);

	/* What no navigation took goes from the window it was put on, and that of a call around this one comes back. */
	free(window->form_post);
	free(window->form_post_url);
	window->form_post = outer_post;
	window->form_post_url = outer_url;
	vm_heap_remove_root(realm->heap, &kept);
	return status;
}

/*
 * Gives the rules a navigation of a window to a URL carries of the document that started it (source).
 *
 * A URL whose document takes that document's policies (bind_csp_url_inherits) carries them; such a URL has no
 * redirect to ask a form's rules of.  Any other carries the form-action rules of the form that sends to it now.
 * *rules is the caller's to free, and NULL when the navigation carries none.  Returns 0, or ENOMEM.
 */
int
bind_navigation_rules(
	const struct bind_window *source,
	const char *url,
	char **rules)
{
	struct wb_buffer carried;
	int inherits;
	int differs;
	int error;

	/* No document started it. */
	*rules = NULL;
	if (source == NULL)
		return 0;

	/* The policies the next document is under. */
	inherits = bind_csp_url_inherits(url);
	if (inherits) {
		wb_buffer_init(&carried);
		error = bind_container_carry_now(source, &carried);
		if (error == 0) {
			*rules = strdup(wb_buffer_string(&carried));
			if (*rules == NULL)
				error = ENOMEM;
		}
		wb_buffer_release(&carried);
		if (error != 0)
			return error;

		/* Succeeded: the navigation carries the policies. */
		return 0;
	}

	/* No form of the window sends now. */
	if (source->form_rules == NULL || source->form_rules_url == NULL)
		return 0;

	/* A navigation elsewhere is not the form's. */
	differs = strcmp(source->form_rules_url, url);
	if (differs != 0)
		return 0;

	/* A copy of the form's rules, which the form's send may outlive. */
	*rules = strdup(source->form_rules);
	if (*rules == NULL)
		return ENOMEM;

	/* Succeeded: the navigation carries the form's rules. */
	return 0;
}

/*
 * Takes what a navigation of a window to url posts: *post is the body of the form
 * that posts to url now, which the caller frees, and NULL for any other
 * navigation.  Gives 0 when a form posts now but to another URL: the body cannot
 * be used, and nothing is navigated in its place with GET.
 */
int
bind_form_post_take(
	struct bind_window *source,
	const char *url,
	struct bind_post **post)
{
	int differs;

	/* No form of the window posts now. */
	*post = NULL;
	if (source == NULL || source->form_post == NULL || source->form_post_url == NULL)
		return 1;

	/* A navigation elsewhere cannot carry it. */
	differs = strcmp(source->form_post_url, url);
	if (differs != 0)
		return 0;

	/* The form's post, which is sent this once. */
	*post = source->form_post;
	source->form_post = NULL;
	free(source->form_post_url);
	source->form_post_url = NULL;
	return 1;
}

/* requestSubmit(form, submitter): submits a form for a script as its submit button would (submitter null for none): the submit event, then the submission unless it is canceled. */
static int
prelude_request_submit(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *form;
	struct dom_node *node;
	struct dom_element *submitter;
	int canceled;

	UNUSED_PARAMETER(this_value);

	*result = VM_VALUE_UNDEFINED;
	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "requestSubmit: parameter 1 is not a form.");

	/* A form that is not in a document shown in a window cannot navigate, and fires nothing. */
	if (!dom_is_connected(&form->node) || form->node.document->view == NULL)
		return 0;
	submitter = NULL;
	node = bind_node_of(js_argument(args, count, 1));
	if (node != NULL && node->type == DOM_ELEMENT)
		submitter = (struct dom_element *)node;
	return bind_submit_form(bind_window_of(realm), form, submitter, 0, &canceled);
}

/* resetForm(form): resets a form for a script's reset(): the reset event, then the controls' defaults unless it is canceled. */
static int
prelude_reset_form(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *form;
	struct bind_window *window;
	int canceled;
	int before;
	int status;

	UNUSED_PARAMETER(this_value);

	*result = VM_VALUE_UNDEFINED;
	form = prelude_form_argument(js_argument(args, count, 0));
	if (form == NULL)
		return vm_throw_type_error(realm, "resetForm: parameter 1 is not a form.");

	/* The form's custom elements are told before the call returns (in the window of the form's document). */
	window = form->node.document->view;
	if (window == NULL)
		return 0;
	before = window->reset_called;
	window->reset_called = 1;
	status = bind_reset_form(window, form, &canceled);
	window->reset_called = before;
	return status;
}

/*
 * Writes each line break of units as CR LF (a CR without an LF after it and an LF without a CR before it), as a form's
 * entries are serialized; scratch is the space it uses.
 */
static int
prelude_form_newlines(
	struct wb_units *units,
	struct wb_units *scratch)
{
	static const uint16_t crlf[2] = { 0x0dU, 0x0aU };
	size_t index;
	uint16_t unit;
	int error;

	wb_units_clear(scratch);
	error = 0;
	for (index = 0; index < units->length && error == 0; index++) {
		unit = units->data[index];
		if (unit == 0x0dU) {
			error = wb_units_append(scratch, crlf, 2);
			if (index + 1U < units->length && units->data[index + 1U] == 0x0aU)
				index++;
		} else if (unit == 0x0aU) {
			error = wb_units_append(scratch, crlf, 2);
		} else {
			error = wb_units_append(scratch, &unit, 1);
		}
	}
	if (error != 0)
		return error;
	wb_units_clear(units);
	return wb_units_append(units, scratch->data, scratch->length);
}

/* Reads a value as a string into units (replacing what they held). */
static int
prelude_form_units(
	struct vm_realm *realm,
	vm_value value,
	struct wb_units *units)
{
	struct vm_string *string;
	int status;

	/* The value as a string. */
	status = bind_to_string(realm, value, &string);
	if (status != 0)
		return status;

	/* Its units. */
	wb_units_clear(units);
	status = vm_string_append_units(string, units);
	return status;
}

/*
 * setFormSubmitter(function): the function bind_submit_form calls with a form,
 * its submitter and whether the user started it after the submit event.  A
 * click on a button calls it with a null form to show or hide its popover.
 */
static int
prelude_set_submitter(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value submitter;

	UNUSED_PARAMETER(this_value);

	/* Only a function can submit forms. */
	*result = VM_VALUE_UNDEFINED;
	submitter = js_argument(args, count, 0);
	if (!vm_value_is_callable(submitter))
		return vm_throw_type_error(realm, "setFormSubmitter: parameter 1 is not a function.");

	/* Succeeded: the window keeps it (its trace marks it). */
	window = bind_window_of(realm);
	window->submit_form = vm_value_as_cell(submitter);
	return 0;
}

/*
 * setFormValidator(function): the function bind_submit_form calls with a form
 * before its submit event.  It fires invalid at the controls that do not
 * satisfy their constraints, reports them, and returns whether there were
 * none.
 */
static int
prelude_set_validator(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value validator;

	UNUSED_PARAMETER(this_value);

	/* Only a function can check forms. */
	*result = VM_VALUE_UNDEFINED;
	validator = js_argument(args, count, 0);
	if (!vm_value_is_callable(validator))
		return vm_throw_type_error(realm, "setFormValidator: parameter 1 is not a function.");

	/* Succeeded: the window keeps it (its trace marks it). */
	window = bind_window_of(realm);
	window->validate_form = vm_value_as_cell(validator);
	return 0;
}

/* Checks a form's constraints before a submission through the prelude's function; *valid says no control refused it. */
static int
prelude_validate_submission(
	struct bind_window *window,
	struct dom_element *form,
	int *valid)
{
	struct vm_realm *realm;
	vm_value argument;
	vm_value returned;
	size_t mark;
	int status;

	*valid = 1;
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	argument = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &argument);
	vm_pin_local(realm->heap, &returned);

	/* The function, with the form's object. */
	status = bind_wrap(window, &form->node, &argument);
	if (status == 0)
		status = vm_call(realm, vm_value_cell(window->validate_form), VM_VALUE_UNDEFINED, &argument, 1, &returned);
	if (status == 0)
		*valid = vm_to_boolean(returned);

	/* A script's exception is the console's, not a refusal of the submission. */
	if (status == VM_THROWN) {
		bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	return vm_pin_return(realm->heap, mark, status);
}

/* setViolationHook(function): the function that fires a securitypolicyviolation event; it is called as a task with the event's target (or null for the document) and the event's fields. */
static int
prelude_set_violation_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);

	/* Only a function can fire the event. */
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setViolationHook: parameter 1 is not a function.");

	/* Succeeded: the window keeps it (its trace marks it). */
	window = bind_window_of(realm);
	window->violation_hook = vm_value_as_cell(hook);
	return 0;
}

/* setRefreshHook(function): the function that carries out a declarative refresh; it is called as a task with the refresh's content. */
static int
prelude_set_refresh_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);

	/* Only a function can carry out the refresh. */
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setRefreshHook: parameter 1 is not a function.");

	/* Succeeded: the window keeps it (its trace marks it). */
	window = bind_window_of(realm);
	window->refresh_hook = vm_value_as_cell(hook);
	return 0;
}

/* setWasmSource(function): the function that reads the bytes of a response for WebAssembly.compileStreaming and instantiateStreaming. */
static int
prelude_set_wasm_source(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value source;
	int callable;

	UNUSED_PARAMETER(this_value);

	/* Only a function can read a response. */
	*result = VM_VALUE_UNDEFINED;
	source = js_argument(args, count, 0);
	callable = vm_value_is_callable(source);
	if (!callable)
		return vm_throw_type_error(realm, "setWasmSource: parameter 1 is not a function.");

	/* Succeeded: the realm keeps it (its trace marks it). */
	realm->intrinsics[VM_INTRINSIC_WASM_SOURCE] = vm_object_of(args[0]);
	return 0;
}

/* nonce(element): the element's nonce, "" when it has none. */
static int
prelude_nonce(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct vm_string *nonce;

	UNUSED_PARAMETER(this_value);

	/* The one kept beside the attribute, else the attribute's. */
	node = bind_node_of(js_argument(args, count, 0));
	nonce = NULL;
	if (node != NULL && node->type == DOM_ELEMENT)
		nonce = dom_element_nonce((struct dom_element *)node);
	if (nonce == NULL)
		nonce = vm_atom_from_ascii(realm->heap, "");
	if (nonce == NULL)
		return ENOMEM;

	/* Succeeded: the nonce. */
	*result = vm_value_cell(nonce);
	return 0;
}

/* setNonce(element, text): makes text the element's nonce, whatever its nonce attribute says. */
static int
prelude_set_nonce(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct vm_string *nonce;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an element has one. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	status = vm_to_string(realm, js_argument(args, count, 1), &nonce);
	if (status != 0)
		return status;

	/* Succeeded: the attribute does not change. */
	((struct dom_element *)node)->nonce = nonce;
	dom_node_barrier(node, nonce);
	return 0;
}

/* viewTransition(step): 1 captures the old state, 2 makes the new one and shows the tree, 0 ends the transition; true when it could be made. */
static int
prelude_view_transition(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double step;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_FALSE;
	status = vm_to_number(realm, js_argument(args, count, 0), &step);
	if (status != 0)
		return status;
	if (window->frame != NULL && window->host.view_transition == NULL) {
		struct bind_window *parent;

		/* A frame's document: its parent page makes the transition. */
		parent = window->frame->node.document->view;
		if (parent != NULL && !parent->detached && parent->host.frame_view_transition != NULL &&
		    parent->host.frame_view_transition(parent->host.context, window->frame, (int)step) != 0)
			*result = VM_VALUE_TRUE;
		return 0;
	}
	if (window->host.view_transition == NULL)
		return 0;
	if (window->host.view_transition(window->host.context, (int)step) != 0)
		*result = VM_VALUE_TRUE;
	return 0;
}

/* setFrameProxyMaker(function): the function that makes the window proxy of an <iframe> element of this window's document. */
static int
prelude_set_frame_proxy_maker(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value maker;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	maker = js_argument(args, count, 0);
	if (!vm_value_is_callable(maker))
		return vm_throw_type_error(realm, "setFrameProxyMaker: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->frame_proxy_maker = vm_value_as_cell(maker);
	return 0;
}

/* The window of the document an <iframe> element shows now (NULL when it shows none). */
static struct bind_window *
prelude_frame_window(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count)
{
	struct dom_node *node;
	struct bind_window *window;
	const struct vm_realm *child;

	if (!vm_value_is_object(js_argument(args, count, 0)) || bind_this_node(realm, js_argument(args, count, 0), &node) != 0)
		return NULL;
	window = bind_window_of(realm);
	if (node->type != DOM_ELEMENT || node->document != window->document)
		return NULL;
	child = (const struct vm_realm *)((struct dom_element *)node)->child_context;
	if (child == NULL || child->host == NULL)
		return NULL;
	return child->host;
}

/* frameGlobal(element): the global of the document an <iframe> element shows now, or null. */
static int
prelude_frame_global(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *child;

	UNUSED_PARAMETER(this_value);
	child = prelude_frame_window(realm, args, count);
	*result = child != NULL && !child->detached ? vm_value_cell(child->realm->shown) : VM_VALUE_NULL;
	return 0;
}

/*
 * frameHolds(element, window): whether window is still what an element of this window's document gives its scripts as
 * its frame's window: the window kept for it or its proxy.  False for anything else, and once this window is gone.
 */
static int
prelude_frame_holds(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *node;
	struct vm_cell *cell;
	const struct vm_realm *context;
	vm_value element_value;
	vm_value window_value;

	/* Nothing is held unless the element below says so. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return 0;

	/* The element of this document and the window asked about. */
	element_value = js_argument(args, count, 0);
	window_value = js_argument(args, count, 1);
	if (!vm_value_is_object(element_value) || !vm_value_is_object(window_value))
		return 0;
	node = bind_node_of(element_value);
	if (node == NULL || node->type != DOM_ELEMENT || node->document != window->document)
		return 0;

	/* The element forgets both when it leaves its document. */
	element = (struct dom_element *)node;
	cell = vm_value_as_cell(window_value);
	if (vm_same_object(vm_value_cell(cell), vm_value_cell(element->frame_window)) || vm_same_object(vm_value_cell(cell), vm_value_cell(element->frame_proxy)))
		*result = VM_VALUE_TRUE;

	/* A window that has become the window of the document shown is the frame's too; an element out of its document has none. */
	context = (const struct vm_realm *)element->child_context;
	if (context != NULL && context->shown != NULL && vm_same_object(vm_value_cell(cell), vm_value_cell(&context->shown->cell)))
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is reported. */
	return 0;
}

/*
 * frameRemote(element): the proxy of the frame of another agent an iframe element of this window's document shows,
 * undefined when it shows none, or null when it shows one whose proxy cannot be made.
 */
static int
prelude_frame_remote(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *node;
	vm_value element_value;
	int status;

	/* Only an iframe of this window's document can show one. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	element_value = js_argument(args, count, 0);
	if (window == NULL || !vm_value_is_object(element_value))
		return 0;
	node = bind_node_of(element_value);
	if (node == NULL || node->document != window->document || !dom_element_is(node, DOM_NS_HTML, DOM_TAG_IFRAME))
		return 0;
	element = (struct dom_element *)node;
	if (element->frame_remote == NULL)
		return 0;

	/* The element's proxy of that frame, made now if it has none. */
	status = bind_remote_child_own(element, result);
	if (status != 0)
		return status;

	/* Succeeded: the proxy, or null. */
	return 0;
}

/*
 * frameWindowMade(element): the window a connected <iframe> element of any document of this agent shows, as its parent
 * sees it (what its contentWindow gives), or null when it has none yet: unlike contentWindow, this makes none.
 */
static int
prelude_frame_window_made(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct bind_window *child;
	struct bind_window *parent;

	/* An iframe whose document is gone, one not in it and one that shows a frame of another agent have none of this agent. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	node = vm_value_is_object(js_argument(args, count, 0)) ? bind_node_of(js_argument(args, count, 0)) : NULL;
	if (node == NULL || !dom_element_is(node, DOM_NS_HTML, DOM_TAG_IFRAME) || ((struct dom_element *)node)->frame_remote != NULL)
		return 0;
	parent = node->document->view;
	if (parent == NULL || parent->detached || !dom_is_connected(node))
		return 0;
	child = bind_frame_child(node);
	if (child == NULL)
		return 0;
	return bind_window_view(realm, parent, child, result);
}

/* setAttributeNavigator(function): the function that fires this window's navigate event before its frame's element loads another source. */
static int
prelude_set_attribute_navigator(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value navigator;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	navigator = js_argument(args, count, 0);
	if (!vm_value_is_callable(navigator))
		return vm_throw_type_error(realm, "setAttributeNavigator: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->attribute_navigator = vm_value_as_cell(navigator);
	return 0;
}

/* takeTextDirective(): the fragment directive the window's document was loaded with, when it may be marked, or null. */
static int
prelude_take_text_directive(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_window *window;
	const char *directive;
	struct vm_string *string;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_NULL;

	/* A document that came with none. */
	window = bind_window_of(realm);
	if (window->text_target == NULL || window->text_target->arrived == NULL || !window->text_target->arrived_allowed)
		return 0;

	/* The directive as a string. */
	directive = window->text_target->arrived;
	string = vm_string_from_utf8(realm->heap, directive, strlen(directive));
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/* setTextDirective(value, scroll): the directive to be put to the window's document (null takes the marks away); with scroll false, marks alone. */
static int
prelude_set_text_directive(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer directive;
	struct bind_window *window;
	int present;
	int allowed;
	int waiting;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The directive, when a string. */
	wb_buffer_init(&directive);
	status = prelude_utf8_argument(args, count, 0, &directive, &present);

	/* Whether it may scroll: the prelude gives only a directive that may at least be marked. */
	allowed = js_argument(args, count, 1) == vm_value_boolean(1) ? BIND_TEXT_SCROLL : BIND_TEXT_MARK;
	/* A directive still to be put to the document is not taken away by a call that says to leave it. */
	window = bind_window_of(realm);
	waiting = js_argument(args, count, 2) == vm_value_boolean(1) && !present && window->text_target != NULL &&
	    window->text_target->pending && window->text_target->directive != NULL;
	if (status == 0 && !waiting)
		status = bind_window_set_text_directive(window, present ? wb_buffer_string(&directive) : NULL, allowed);
	wb_buffer_release(&directive);
	return status;
}

/* sameOriginNavigator(): whether the window whose script is navigating this one is of its document's origin. */
static int
prelude_same_origin_navigator(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int same;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Outside a navigation entry the window navigates itself. */
	window = bind_window_of(realm);
	same = 1;
	if (window->navigation_depth != 0U)
		same = prelude_navigator_of_origin(window, bind_window_origin(window));
	*result = vm_value_boolean(same);
	return 0;
}

/*
 * Fires the navigate event of the document an <iframe> element of this window's document shows, before the element
 * loads a URL from its src or srcdoc attribute: args are the element and the URL; false says a listener cancelled it.
 * Only a document this window reaches has the event, and the function called is the one its prelude set (no script of
 * the document can replace it).
 */
static int
prelude_fire_frame_navigate(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *child;
	struct dom_element *element;
	struct vm_string *source;
	vm_value url;
	vm_value returned;
	vm_value kept;
	size_t mark;
	int unchanged;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &returned);
	vm_pin_local(realm->heap, &url);
	vm_pin_local(realm->heap, &kept);

	/* A frame of another origin, or one without the function, navigates unseen, as does a javascript: URL. */
	*result = VM_VALUE_TRUE;
	child = prelude_frame_window(realm, args, count);
	url = js_argument(args, count, 1);
	if (vm_value_is_string(url) && prelude_javascript_url_text((const struct vm_string *)vm_value_as_cell(url)))
		return vm_pin_return(realm->heap, mark, 0);
	if (child == NULL || child->detached || child->attribute_navigator == NULL || !vm_value_is_string(url) ||
	    !bind_window_reachable(bind_window_of(realm), child))
		return vm_pin_return(realm->heap, mark, 0);

	/* The source the element has now: a listener that sets another one is obeyed. */
	element = (struct dom_element *)bind_node_of(js_argument(args, count, 0));
	source = dom_embedder_source(element);
	if (source != NULL)
		kept = vm_value_cell(source);

	/* The frame's function fires the event; an exception it throws lets the navigation go on. */
	status = vm_call(realm, vm_value_cell(child->attribute_navigator), VM_VALUE_UNDEFINED, &url, 1, &returned);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, 0);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A fragment gone to in place (a number), or a listener's cancel, leaves nothing to load: the source is taken in. */
	if (vm_value_is_number(returned) || !vm_to_boolean(returned)) {
		element = (struct dom_element *)bind_node_of(js_argument(args, count, 0));
		source = dom_embedder_source(element);
		unchanged = source != NULL && vm_same_object(kept, vm_value_cell(source));
		if (unchanged)
			dom_embedder_source_take(element, source);
		*result = VM_VALUE_FALSE;
	}

	/* Succeeded: false when nothing is left to load. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* frameAttributeNavigate(element, url): prelude_fire_frame_navigate for the window's own script. */
static int
prelude_frame_attribute_navigate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* Succeeded, or the error of a call that ran. */
	status = prelude_fire_frame_navigate(realm, args, count, result);
	return status;
}

/*
 * Fires the navigate event of the document an <iframe> element shows, after a
 * script gave the element's attribute name a value, when it is the one the
 * frame loads from; a listener that cancels it leaves nothing to load.
 * Nothing for any other element or attribute, and for a frame still at its
 * initial about:blank.  Returns 0, or the error of a call that ran.
 */
int
bind_frame_source_navigate(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct vm_string *name)
{
	struct bind_window *child;
	vm_value arguments[2];
	vm_value returned;
	size_t mark;
	int wanted;
	int status;

	/* Only an iframe has a document to tell. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IFRAME)
		return 0;

	/* Only the source it loads from. */
	wanted = dom_embedder_source_named(element, name);
	if (!wanted)
		return 0;

	/* Only in a document. */
	wanted = dom_is_connected(&element->node);
	if (!wanted)
		return 0;

	/* A frame that shows no document of this agent has no such event. */
	child = bind_frame_child(&element->node);
	if (child == NULL || child->detached || child->document == NULL)
		return 0;

	/* Nor has one at its initial about:blank. */
	if (child->document->resource_url == NULL && !child->document->blank_navigated)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &returned);

	/* The element. */
	status = bind_wrap(bind_window_of(realm), &element->node, &arguments[0]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The address it loads. */
	wanted = vm_string_equal_ascii(name, "srcdoc");
	if (wanted)
		status = bind_string(realm, "about:srcdoc", &arguments[1]);
	else
		status = bind_reflect_url_get(realm, arguments[0], DOM_TAG_IFRAME, "src", &arguments[1]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The frame's own function fires it, as for the element's src and srcdoc properties. */
	status = prelude_fire_frame_navigate(realm, arguments, 2U, &returned);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Goes to a fragment of the document a frame's window shows: url is that
 * document's URL with the fragment, how says who asks (BIND_FRAGMENT_*).
 * *moved is 1 when the document went there, 0 when a listener canceled it or
 * nothing could move.  A listener's exception is dropped.  Returns 0, ENOMEM,
 * or a fatal status.
 */
int
bind_frame_fragment(
	struct bind_window *window,
	const char *url,
	int how,
	int *moved)
{
	struct vm_heap *heap;
	struct vm_string *text;
	vm_value arguments[2];
	vm_value returned;
	size_t mark;
	double answer;
	int number;
	int status;

	/* A window that is gone, or one without the function, has nothing to move. */
	*moved = 0;
	if (window->detached || window->attribute_navigator == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = vm_value_int32(how);
	vm_pin_local_values(heap, arguments, 2U);
	vm_pin_local(heap, &returned);

	/* The window's own function, as for an attribute that a script in the page sets. */
	text = vm_string_from_utf8(heap, url, strlen(url));
	if (text == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	arguments[0] = vm_value_cell(text);
	status = vm_call(window->realm, vm_value_cell(window->attribute_navigator), VM_VALUE_UNDEFINED, arguments, 2, &returned);
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(heap, mark, 0);
	}
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The function answers 2 when the document moved. */
	number = vm_value_is_number(returned);
	if (number) {
		answer = vm_value_as_number(returned);
		if (answer == 2.0)
			*moved = 1;
	}

	/* Succeeded: gone, or canceled. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * setPageHook(function): takes the prelude's function of the events around a change of document, called as (0, entry, type)
 * before a page leaves (pageswap) and as (1) at a document's first rendering update (pagereveal).
 */
static int
prelude_set_page_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setPageHook: parameter 1 is not a function.");
	bind_window_of(realm)->page_hook = vm_value_as_cell(hook);

	/* Succeeded: the hook is kept. */
	return 0;
}

/* setJointHook(function): the function of this window's prelude that the joint session history's natives call. */
static int
prelude_set_joint_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setJointHook: parameter 1 is not a function.");
	bind_window_of(realm)->joint_hook = vm_value_as_cell(hook);
	return 0;
}

/* A number argument that is a whole number of 32 bits, unsigned (negative: false). */
static int
prelude_joint_number(
	vm_value value,
	uint32_t *out)
{
	double number;

	if (!vm_value_is_number(value))
		return 0;
	number = vm_value_as_number(value);
	if (!(number >= 0.0 && number <= 4294967295.0) || number != (double)(uint32_t)number)
		return 0;
	*out = (uint32_t)number;
	return 1;
}

/* A number argument as a step's size, kept to what 32 bits hold (not a number: false). */
static int
prelude_joint_delta(
	vm_value value,
	int32_t *out)
{
	double number;

	if (!vm_value_is_number(value))
		return 0;
	number = vm_value_as_number(value);
	if (!(number == number))
		return 0;
	if (number > 1000000000.0)
		number = 1000000000.0;
	if (number < -1000000000.0)
		number = -1000000000.0;
	*out = (int32_t)number;
	return 1;
}

/*
 * The top-level window of a frame's window: the window its top_global names, or while the window is being made (it is
 * not set yet when its prelude runs) its parent's top, the parent itself where the parent has none (NULL: no such
 * window).
 */
int
bind_prelude_joint_top(
	struct vm_realm *realm,
	struct bind_window *window,
	struct bind_window **top)
{
	struct bind_window *parent;

	*top = NULL;
	if (window->top_global != NULL)
		return bind_window_of_global(realm, vm_value_cell(window->top_global), top);
	parent = window->frame != NULL ? window->frame->node.document->view : NULL;
	if (parent == NULL)
		return 0;
	if (parent->top_global == NULL) {
		*top = parent;
		return 0;
	}
	return bind_window_of_global(realm, vm_value_cell(parent->top_global), top);
}

/*
 * What a frame of another agent asks of its top-level window (the page's agent), which the embedder queues: a step
 * recorded, or a history.go().  False where the window is no such frame, has no history yet or the queue refuses.
 */
static int
prelude_joint_remote(
	struct bind_window *window,
	int op,
	uint32_t a,
	uint32_t b,
	vm_value *result)
{
	const struct bind_remote_calls *calls;
	int status;

	calls = window->host.remote;
	if (!window->remote_framed || window->remote_session == NULL || window->detached || calls == NULL || calls->history == NULL)
		return 0;
	status = calls->history(window->host.remote_context, window, op, 0, a, b);
	*result = vm_value_boolean(status == 0);
	return status == ENOMEM ? status : 0;
}

/*
 * jointRecord(prev, key): adds a step to the joint session history of this frame's top-level window (the frame left
 * its entry of handle prev for the one of handle key).  The top-level window's joint hook keeps it, where no page's script
 * reaches it.  A top-level window, a tree under a frame of another agent, and handles that are no numbers add none; the
 * top-level window of a frame of another agent is told through the embedder's queue.
 */
static int
prelude_joint_record(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *top;
	vm_value arguments[4];
	uint32_t prev;
	uint32_t key;
	size_t slot;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	window = bind_window_of(realm);
	if (window != NULL && window->frame == NULL) {
		if (prelude_joint_number(js_argument(args, count, 0), &prev) && prelude_joint_number(js_argument(args, count, 1), &key))
			return prelude_joint_remote(window, BIND_REMOTE_HISTORY_RECORD, prev, key, result);
		return 0;
	}
	if (window == NULL || window->detached ||
	    !vm_value_is_number(js_argument(args, count, 0)) || !vm_value_is_number(js_argument(args, count, 1)))
		return 0;
	status = bind_prelude_joint_top(realm, window, &top);
	if (status != 0)
		return status;
	if (top == NULL || top == window || top->detached || top->remote_framed || top->joint_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 4U);

	/* The top-level window's hook keeps the step: (0, the frame's element, prev, key). */
	arguments[0] = vm_value_int32(0);
	status = bind_wrap(window, &window->frame->node, &arguments[1]);
	if (status != 0)
		return status;
	arguments[2] = js_argument(args, count, 0);
	arguments[3] = js_argument(args, count, 1);
	status = vm_call(realm, vm_value_cell(top->joint_hook), VM_VALUE_UNDEFINED, arguments, 4, result);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	*result = vm_value_boolean(status == 0);
	return status;
}

/*
 * jointGo(delta): has this frame's top-level window traverse its joint session history by delta (a frame's history.go(),
 * back() and forward() step through the history of the whole page), through that window's joint hook (for a frame of
 * another agent, through the embedder's queue).  False says nothing was asked (a top-level window, a tree under a
 * frame of another agent, a delta that is no number): the frame goes alone.
 */
static int
prelude_joint_go(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *top;
	vm_value arguments[3];
	vm_value returned;
	int32_t delta;
	int held;
	size_t slot;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;

	/* A frame whose sandbox keeps it from navigating the top-level window steps only within its document. */
	held = prelude_history_held(window);
	if (window->frame == NULL) {
		if (prelude_joint_delta(js_argument(args, count, 0), &delta))
			return prelude_joint_remote(window, BIND_REMOTE_HISTORY_GO, (uint32_t)delta, (uint32_t)held, result);
		return 0;
	}
	if (window->detached || window->top_global == NULL ||
	    !vm_value_is_number(js_argument(args, count, 0)))
		return 0;
	status = bind_window_of_global(realm, vm_value_cell(window->top_global), &top);
	if (status != 0)
		return status;
	if (top == NULL || top == window || top->detached || top->remote_framed || top->joint_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 3U);
	vm_pin_local(realm->heap, &returned);

	/* The top-level window's hook steps: (4, delta, held); an exception it throws is the top-level window's own. */
	arguments[0] = vm_value_int32(4);
	arguments[1] = js_argument(args, count, 0);
	arguments[2] = vm_value_boolean(held);
	status = vm_call(realm, vm_value_cell(top->joint_hook), VM_VALUE_UNDEFINED, arguments, 3, &returned);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	*result = vm_value_boolean(status == 0);
	return status;
}

/*
 * jointTraverse(element, handle, trim): has the window of the document an <iframe> element of this window's document shows, of any
 * origin, traverse to its entry of handle (a step of this top-level window's joint session history undone or done again), through that window's
 * joint hook; or, with trim true, drop its entries after that one (steps a push ended; a frame of another agent is left
 * as it is).  The element's window must have this window as its top; false says nothing was asked.
 */
static int
prelude_joint_traverse(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct bind_window *window;
	struct bind_window *child;
	const struct vm_realm *context;
	vm_value arguments[2];
	vm_value returned;
	uint64_t frame;
	uint32_t handle;
	int trim;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	trim = vm_to_boolean(js_argument(args, count, 2));
	window = bind_window_of(realm);
	node = bind_node_of(js_argument(args, count, 0));
	if (window == NULL || node == NULL || node->type != DOM_ELEMENT || node->document != window->document ||
	    !vm_value_is_number(js_argument(args, count, 1)))
		return 0;
	context = (const struct vm_realm *)((struct dom_element *)node)->child_context;
	child = context != NULL ? context->host : NULL;

	/* An iframe that shows a frame of another agent: that frame's thread traverses, through the embedder's queue. */
	if (child == NULL && ((struct dom_element *)node)->frame_remote != NULL) {
		if (trim)
			return 0;
		if (window->detached || window->host.remote == NULL || window->host.remote->history == NULL ||
		    !prelude_joint_number(js_argument(args, count, 1), &handle))
			return 0;
		frame = window->host.remote->frame(window->host.remote_context, (struct dom_element *)node);
		if (frame == 0)
			return 0;
		status = window->host.remote->history(window->host.remote_context, window, BIND_REMOTE_HISTORY_TRAVERSE, frame, handle, 0);
		*result = vm_value_boolean(status == 0);
		return status == ENOMEM ? status : 0;
	}
	if (child == NULL || child == window || child->detached || child->joint_hook == NULL || !vm_same_object_at(child->top_global, window->realm->global))
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &returned);

	/* The frame's hook traverses, (1, key), or drops the entries after it, (13, key); an exception it throws is the frame's own. */
	arguments[0] = vm_value_int32(trim ? 13 : 1);
	arguments[1] = js_argument(args, count, 1);
	status = vm_call(realm, vm_value_cell(child->joint_hook), VM_VALUE_UNDEFINED, arguments, 2, &returned);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	*result = vm_value_boolean(status == 0);
	return status;
}

/*
 * jointTraverseTo(handle): has this frame's top-level window go to the step at which this frame shows its entry of
 * handle, its sandbox's restrictions told (bit 1: it may not navigate other windows; bit 2: nor leave the top-level
 * document).  Gives what that window's joint hook answers (1 refused, 2 canceled by the page, 3 done for the rest of the
 * page), or undefined where there is nothing to ask (a top-level window, a frame of another agent, no such step).
 */
static int
prelude_joint_traverse_to(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *top;
	vm_value arguments[4];
	vm_value returned;
	uint32_t handle;
	int restrictions;
	int held;
	size_t slot;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->frame == NULL || window->detached || window->top_global == NULL ||
	    !prelude_joint_number(js_argument(args, count, 0), &handle))
		return 0;
	status = bind_window_of_global(realm, vm_value_cell(window->top_global), &top);
	if (status != 0)
		return status;
	if (top == NULL || top == window || top->detached || top->remote_framed || top->joint_hook == NULL)
		return 0;

	/* What the sandbox keeps the frame from, asked of the window itself. */
	restrictions = 0;
	if ((window->sandbox & BIND_SANDBOX_NAVIGATION) != 0U)
		restrictions = 1;
	held = prelude_history_held(window);
	if (held)
		restrictions += 2;

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 4U);
	vm_pin_local(realm->heap, &returned);

	/* The top-level window's hook: (12, the frame's element, handle, restrictions). */
	arguments[0] = vm_value_int32(12);
	status = bind_wrap(window, &window->frame->node, &arguments[1]);
	if (status != 0)
		return status;
	arguments[2] = vm_value_number((double)handle);
	arguments[3] = vm_value_int32(restrictions);
	status = vm_call(realm, vm_value_cell(top->joint_hook), VM_VALUE_UNDEFINED, arguments, 4, &returned);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		return 0;
	}
	if (status != 0)
		return status;
	if (vm_value_is_number(returned))
		*result = returned;
	return 0;
}

/* frameInside(outer, inner): whether the document an iframe element shows holds another iframe element, at any depth. */
static int
prelude_frame_inside(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *outer;
	struct dom_node *inner;
	struct bind_window *view;
	unsigned depth;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	outer = bind_node_of(js_argument(args, count, 0));
	inner = bind_node_of(js_argument(args, count, 1));
	if (outer == NULL || inner == NULL)
		return 0;

	/* Up through the frame elements of the documents that hold inner. */
	for (depth = 0; depth < 64U; depth++) {
		view = inner->document->view;
		if (view == NULL || view->frame == NULL)
			break;
		inner = &view->frame->node;
		if (inner == outer) {
			*result = VM_VALUE_TRUE;
			break;
		}
	}
	return 0;
}

/*
 * jointLength(): how many entries the joint session history of this frame's top-level window has (its own and the steps its
 * frames made), asked of that window's joint hook; undefined where there is none to ask (a top-level window, a tree under a
 * frame of another agent) or it gives no count.
 */
static int
prelude_joint_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *top;
	vm_value argument;
	vm_value returned;
	double length;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &returned);

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->frame == NULL || window->detached || window->top_global == NULL)
		return 0;
	status = bind_window_of_global(realm, vm_value_cell(window->top_global), &top);
	if (status != 0)
		return status;
	if (top == NULL || top == window || top->detached || top->remote_framed || top->joint_hook == NULL)
		return 0;
	argument = vm_value_int32(2);
	status = vm_call(realm, vm_value_cell(top->joint_hook), VM_VALUE_UNDEFINED, &argument, 1, &returned);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		return 0;
	}
	if (status != 0)
		return status;
	if (vm_value_is_number(returned)) {
		length = vm_value_as_number(returned);
		if (length >= 0.0 && length <= 4294967295.0 && length == (double)(uint32_t)length)
			*result = returned;
	}
	return 0;
}

/*
 * Whether a window's sandbox keeps its history.go() from leaving the top-level document: it may not navigate the
 * top-level window, or only with a user's activation, which the window does not have.
 */
static int
prelude_history_held(
	struct bind_window *window)
{
	int activation;

	/* A sandbox that allows the top-level window to be navigated holds nothing. */
	if ((window->sandbox & BIND_SANDBOX_TOP) == 0U)
		return 0;
	if ((window->sandbox & BIND_SANDBOX_TOP_USER) != 0U)
		return 1;

	/* It allows it with a user's activation only. */
	activation = window->navigation_activation;
	if (!activation)
		activation = bind_window_activation_take(window, 0);
	return !activation;
}

/*
 * Calls a window's joint hook as (op, number) and gives what it returns (undefined when it was not called or threw, an
 * exception of its own).  Returns 0, or ENOMEM.
 */
static int
prelude_history_hook(
	struct bind_window *window,
	int op,
	double number,
	vm_value *returned)
{
	vm_value arguments[2];
	int status;

	/* A window that is gone, or has no hook yet, stays as it is. */
	*returned = VM_VALUE_UNDEFINED;
	if (window->detached || window->joint_hook == NULL)
		return 0;

	arguments[0] = vm_value_int32(op);
	arguments[1] = vm_value_number(number);
	status = vm_call(window->realm, vm_value_cell(window->joint_hook), VM_VALUE_UNDEFINED, arguments, 2, returned);
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		*returned = VM_VALUE_UNDEFINED;
		return 0;
	}
	if (status == ENOMEM)
		return status;
	return 0;
}

/* The window of a top-level document that is shown, whose history the program keeps (NULL for any other). */
static struct bind_window *
prelude_history_window(
	struct vm_realm *realm)
{
	struct bind_window *window;

	/* A frame's window, a removed one and the window of a frame of another agent have none. */
	window = bind_window_of(realm);
	if (window == NULL || window->frame != NULL || window->detached || window->remote_framed)
		return NULL;
	return window;
}

/*
 * historyAround(): the number of entries of the session history before and after a top-level window's document, in a
 * new array; undefined for any other window.
 */
static int
prelude_history_around(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value sizes[2];

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	*result = VM_VALUE_UNDEFINED;
	window = prelude_history_window(realm);
	if (window == NULL)
		return 0;

	sizes[0] = vm_value_number((double)window->history_before);
	sizes[1] = vm_value_number((double)window->history_after);
	return js_builtin_array(realm, sizes, 2, result);
}

/*
 * historyNote(own, pushed, at): a top-level window's document has own entries in the session history now, at says which
 * of them is the current one (from 1), and pushed says one was pushed, which leaves nothing after the document.
 */
static int
prelude_history_note(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint32_t own;
	uint32_t at;

	UNUSED_PARAMETER(this_value);

	*result = VM_VALUE_UNDEFINED;
	window = prelude_history_window(realm);
	if (window == NULL || !prelude_joint_number(js_argument(args, count, 0), &own))
		return 0;

	/* A current entry that cannot be read is the first. */
	if (!prelude_joint_number(js_argument(args, count, 2), &at))
		at = 1;

	window->history_own = own;
	window->history_at = at;
	if (vm_to_boolean(js_argument(args, count, 1))) {
		window->history_pushed = 1;
		window->history_after = 0;
	}
	return 0;
}

/*
 * historyGo(delta): asks the program to go delta documents' entries past this document's (negative: back), which it
 * does only as far as the history reaches; whether it was asked.
 */
static int
prelude_history_go(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int32_t delta;

	UNUSED_PARAMETER(this_value);

	*result = VM_VALUE_FALSE;
	window = prelude_history_window(realm);
	if (window == NULL || !prelude_joint_delta(js_argument(args, count, 0), &delta) || delta == 0)
		return 0;

	/* A step past either end of the history does nothing. */
	if (delta < 0 && (uint32_t)-delta > window->history_before)
		return 0;
	if (delta > 0 && (uint32_t)delta > window->history_after)
		return 0;

	window->history_go = delta;
	*result = VM_VALUE_TRUE;
	return 0;
}

/*
 * A step a frame of another agent made (it left its entry of handle prev for the one of handle key), for the
 * top-level window the frame's element is in: kept by the window's joint hook as a step of the frame's element
 * (as jointRecord does for a frame of its own agent).  Only a step of an iframe of the window's own document is kept
 * (the window can traverse no other).
 */
int
bind_joint_record_frame(
	struct bind_window *top,
	struct dom_element *element,
	uint32_t prev,
	uint32_t key)
{
	vm_value arguments[5];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(element->node.document->heap);
	for (slot = 0; slot < 5U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(element->node.document->heap, arguments, 5U);
	vm_pin_local(element->node.document->heap, &returned);

	if (top == NULL || top->detached || top->frame != NULL || top->remote_framed || top->joint_hook == NULL ||
	    element->node.document != top->document)
		return vm_pin_return(element->node.document->heap, mark, 0);
	arguments[0] = vm_value_int32(0);
	status = bind_wrap(top, &element->node, &arguments[1]);
	if (status != 0)
		return vm_pin_return(element->node.document->heap, mark, status);
	arguments[2] = vm_value_number((double)prev);
	arguments[3] = vm_value_number((double)key);
	arguments[4] = VM_VALUE_TRUE;
	status = vm_call(top->realm, vm_value_cell(top->joint_hook), VM_VALUE_UNDEFINED, arguments, 5, &returned);
	if (status == VM_THROWN) {
		top->realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	return vm_pin_return(element->node.document->heap, mark, status);
}

/* The window of a frame of another agent traverses to its entry of handle (a step its top-level window undoes or does again), through its joint hook. */
int
bind_joint_traverse_own(
	struct bind_window *window,
	uint32_t handle)
{
	vm_value arguments[2];
	vm_value returned;
	size_t mark;
	int status;

	if (window == NULL || window->detached || window->joint_hook == NULL)
		return 0;
	arguments[0] = vm_value_int32(1);
	arguments[1] = vm_value_number((double)handle);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	status = vm_call(window->realm, vm_value_cell(window->joint_hook), VM_VALUE_UNDEFINED, arguments, 2, &returned);
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return status;
}

/*
 * A frame of another agent's history.go(delta), for the top-level window whose joint session history it steps through;
 * held keeps it within the top-level document (the frame's sandbox).
 */
int
bind_joint_go_own(
	struct bind_window *top,
	int32_t delta,
	int held)
{
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	int status;

	if (top == NULL || top->detached || top->frame != NULL || top->remote_framed || top->joint_hook == NULL)
		return 0;
	arguments[0] = vm_value_int32(4);
	arguments[1] = vm_value_int32(delta);
	arguments[2] = vm_value_boolean(held);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(top->realm->heap);
	vm_pin_local(top->realm->heap, &returned);

	status = vm_call(top->realm, vm_value_cell(top->joint_hook), VM_VALUE_UNDEFINED, arguments, 3, &returned);
	if (status == VM_THROWN) {
		top->realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}

	/* Gives the slots back. */
	vm_pin_leave(top->realm->heap, mark);

	return status;
}

/*
 * The window an argument is the global of, or NULL (any other value, and a window that is gone): these natives of
 * the window views take the global of the window they act on, and act on no other object.
 */
static struct bind_window *
prelude_view_target(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int *error)
{
	struct bind_window *window;

	window = NULL;
	*error = bind_window_of_global(realm, js_argument(args, count, 0), &window);
	if (*error != 0)
		return NULL;
	return window;
}

/*
 * windowPost(w, message, options, transfer): posts a message to the window w, as the window whose script asked does
 * (this window when no other window's did).
 */
static int
prelude_window_post(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	if (target == NULL || target->detached || bind_window_of(realm) == NULL)
		return 0;
	return bind_window_post(realm, target, bind_window_incumbent(realm), count > 1U ? args + 1 : NULL, count > 1U ? count - 1U : 0U);
}

/*
 * giveNavigation(w, value): keeps a value for the next navigation of the
 * window w, which takes it (what a link or a form of another window sends
 * there); a value that is no object drops the one kept.  No page reads or
 * makes it, as a property of w could be.  False when w is no window that
 * runs scripts.
 */
static int
prelude_give_navigation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	vm_value value;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The window to navigate. */
	*result = vm_value_boolean(0);
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	if (target == NULL || target->detached)
		return 0;

	/* Succeeded: the window holds it until it navigates (its trace marks it). */
	target->navigation_handoff = NULL;
	value = js_argument(args, count, 1);
	if (vm_value_is_object(value))
		target->navigation_handoff = vm_value_as_cell(value);
	*result = vm_value_boolean(1);
	return 0;
}

/* takeNavigation(): what giveNavigation kept for this window, or null (taken once). */
static int
prelude_take_navigation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Nothing was sent to most navigations. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window == NULL || window->navigation_handoff == NULL)
		return 0;

	/* Succeeded: it goes with this navigation alone. */
	*result = vm_value_cell(window->navigation_handoff);
	window->navigation_handoff = NULL;
	return 0;
}

/* setStorageHook(function): the function that fires a storage event at this window; it is called as a task with whether the area is the local one (null: a message for the broadcast channels of the name the key is, the old value), the key, the old and the new value and the URL of the document that made the change. */
static int
prelude_set_storage_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value hook;

	UNUSED_PARAMETER(this_value);

	/* Only a function can fire the event. */
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setStorageHook: parameter 1 is not a function.");

	/* Succeeded: the window keeps it (its trace marks it). */
	bind_window_of(realm)->storage_hook = vm_value_as_cell(hook);
	return 0;
}

/*
 * storagePost(w, local, key, oldValue, newValue, url): queues the storage event of a change this window made as a task of
 * the window w, which its own hook fires; nothing for a window that is gone, is this one, is of another origin or has no hook.
 */
static int
prelude_storage_post(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *target;
	struct bind_timer task;
	vm_value values[5];
	vm_value arguments;
	unsigned index;
	size_t slot;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	window = bind_window_of(realm);
	if (target == NULL || window == NULL || target == window || target->detached || target->storage_hook == NULL)
		return 0;
	if (!bind_origin_same(bind_window_origin(target), bind_window_origin(window)))
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &arguments);
	for (slot = 0; slot < 5U; slot++)
		values[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, values, 5U);

	/* The hook's arguments, in the target's realm. */
	for (index = 0; index < 5U; index++)
		values[index] = js_argument(args, count, index + 1U);
	error = js_builtin_array(target->realm, values, 5U, &arguments);
	if (error != 0)
		return error;

	/* The task, in the target's next round of timers (the identifier 0 is no timer's: no script can cancel it). */
	memset(&task, 0, sizeof(task));
	task.id = 0U;
	task.due = bind_window_current_time(target);
	task.sequence = target->next_sequence;
	task.callback = vm_value_cell(target->storage_hook);
	task.arguments = arguments;
	error = bind_timer_push(target, &task);
	if (error != 0)
		return error;
	target->next_sequence++;
	return 0;
}

/* windowClosed(w): whether the window w is closed (true for anything that is no window). */
static int
prelude_window_closed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	int error;

	UNUSED_PARAMETER(this_value);
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	*result = vm_value_boolean(target == NULL || target->detached);
	return 0;
}

/* windowRelative(w, which): the parent (which 0) or the top (which 1) of the window w, as this window sees it. */
static int
prelude_window_relative(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	vm_value which;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	if (target == NULL || bind_window_of(realm) == NULL)
		return 0;
	which = js_argument(args, count, 1);
	return bind_frame_relative(realm, bind_window_of(realm), target, which == vm_value_int32(1), result);
}

/* windowOutOfReach(w): whether this window's scripts may not reach the window w (true for anything that is no window). */
static int
prelude_window_out_of_reach(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	int error;

	UNUSED_PARAMETER(this_value);
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	*result = vm_value_boolean(target == NULL || bind_window_of(realm) == NULL || !bind_window_reachable(bind_window_of(realm), target));
	return 0;
}

/* windowFrame(w, index): the index-th frame of the window w as this window sees it (undefined: none); without an index, how many it has. */
static int
prelude_window_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *target;
	double index;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	target = prelude_view_target(realm, args, count, &error);
	if (error != 0)
		return error;
	if (target == NULL || bind_window_of(realm) == NULL) {
		*result = count > 1U ? VM_VALUE_UNDEFINED : vm_value_int32(0);
		return 0;
	}
	if (count < 2U) {
		*result = vm_value_int32((int32_t)bind_window_frame_count(target));
		return 0;
	}
	error = vm_to_number(realm, args[1], &index);
	if (error != 0 || !(index >= 0.0 && index < 4294967295.0))
		return error;
	return bind_window_frame_at(realm, bind_window_of(realm), target, (unsigned)index, result);
}

/* Sets a data property of an object the prelude made to true. */
static int
prelude_flag_set(
	struct vm_realm *realm,
	vm_value object,
	const char *name)
{
	vm_value key;
	int done;

	if (!vm_value_is_object(object))
		return 0;
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	return vm_object_set(realm->heap, vm_object_of(object), key, VM_VALUE_TRUE, &done);
}

/*
 * frameFind(name, out, url): the window this window's navigation names (a frame's name or a top-level window's:
 * this window, its descendants, then the frames of its tree that it may navigate; none when its sandbox allows no
 * navigation of others), as this window sees it: its global or a restricted view, or the proxy of a frame of another
 * agent; null when none.  A window it may not reach that url (a string, not null) names is pointed at the url at
 * once, and out.navigated is set.
 */
static int
prelude_frame_find(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_frame_found found;
	struct bind_window *source;
	struct bind_window *asker;
	struct bind_post *post;
	struct wb_buffer location;
	struct wb_buffer referrer;
	vm_value name;
	char *rules;
	int present;
	int started;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	source = bind_window_of(realm);
	name = js_argument(args, count, 0);
	if (source == NULL || source->detached || !vm_value_is_string(name))
		return 0;
	status = bind_frame_find(source, (struct vm_string *)vm_value_as_cell(name), &found);
	if (status != 0)
		return status;
	if (found.element != NULL)
		return bind_remote_child(source, found.element, result);
	if (found.window == NULL)
		return 0;
	status = bind_window_view(realm, source, found.window, result);
	if (status != 0)
		return status;

	/* The window of another origin that is a frame of this one's or of a descendant's is pointed at the url by this call, not by a script of its own. */
	if (!vm_value_is_object(*result) || bind_window_reachable(source, found.window))
		return 0;
	wb_buffer_init(&location);
	status = prelude_utf8_argument(args, count, 2, &location, &present);
	started = 0;
	/* It asks as the window a form's post is taken from does (a form sent by a script of another window: the form's own). */
	asker = prelude_post_window(realm);
	post = NULL;
	if (status == 0 && present && bind_form_post_take(asker, wb_buffer_string(&location), &post)) {
		wb_buffer_init(&referrer);
		rules = NULL;
		status = bind_window_referrer_url(asker, &referrer);
		if (status == 0)
			status = bind_navigation_rules(asker, wb_buffer_string(&location), &rules);
		if (status == 0)
			status = bind_frame_navigate(found.window, bind_window_origin(asker), wb_buffer_string(&referrer), bind_window_referrer_policy(asker),
			    wb_buffer_string(&location), location.length, rules, post, &started);
		free(rules);
		wb_buffer_release(&referrer);
	}
	free(post);
	wb_buffer_release(&location);
	if (status == 0 && started)
		status = prelude_flag_set(realm, js_argument(args, count, 1), "navigated");
	return status;
}

/*
 * windowNavigate(w, url, replace): navigates the window w (one of this agent that this window's restricted views show)
 * to url, read against the asking window's document's base URL, as that window's script does through w's location: its
 * href set, its replace(), or the window's location set.  Gives -1 for a url that is no URL, the refusal
 * (BIND_NAVIGATION_REFUSED_*) when that window may not navigate w, else 0: w is asked to load the place as a
 * navigation its own script did not start, so that nothing of w runs and its navigate event does not fire.  A
 * javascript: URL, and a local file for a page that is not one, navigate nowhere (after the refusal, which comes first).
 */
static int
prelude_window_navigate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *target;
	struct bind_window *source;
	struct bind_post *post;
	struct wb_buffer text;
	struct wb_buffer page;
	struct wb_buffer href;
	struct wb_buffer origin;
	struct wb_buffer url;
	struct wb_buffer referrer;
	struct net_url base_url;
	struct net_url place;
	const struct bind_window *saved_navigator;
	const char *saved_origin;
	const char *saved_url;
	char *rules;
	unsigned saved_sandbox;
	int saved_activation;
	int saved_activated;
	int saved_relation;
	int relation;
	int refusal;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(0);
	window = bind_window_of(realm);
	target = prelude_view_target(realm, args, count, &status);
	if (status != 0)
		return status;
	if (window == NULL || window->detached || window->document == NULL || target == NULL || target->detached)
		return 0;

	/* The window whose script asks (HTML's incumbent); its document is the base, and a window that went asks for nothing. */
	source = bind_window_incumbent(realm);
	if (source == NULL || source->document == NULL)
		source = window;
	if (source->detached)
		return 0;

	/* The place, read against the asking window's document's base URL (its first HTML <base href>, or its URL). */
	wb_buffer_init(&text);
	wb_buffer_init(&page);
	wb_buffer_init(&href);
	wb_buffer_init(&origin);
	wb_buffer_init(&url);
	wb_buffer_init(&referrer);
	memset(&base_url, 0, sizeof(base_url));
	memset(&place, 0, sizeof(place));
	post = NULL;
	rules = NULL;
	status = prelude_utf8_argument(args, count, 1, &text, &present);
	if (status == 0 && !present)
		status = EINVAL;
	if (status == 0)
		status = bind_document_url(source->document, 1, &page);
	if (status == 0)
		status = bind_reflection_base(source->document, &base_url);
	if (status == 0)
		status = net_url_parse(wb_buffer_string(&text), text.length, &base_url, &place);
	if (status == 0)
		status = net_url_serialize(&place, 0, &href);
	if (status == EINVAL) {
		*result = vm_value_int32(-1);
		status = 0;
		goto done;
	}
	if (status != 0)
		goto done;

	/* Judged as the target's own navigation entry judges the window whose script asked (no script runs meanwhile). */
	status = prelude_navigator_relation(realm, source, target, &relation);
	if (status == 0)
		status = prelude_navigator_identity(source, &origin, &url);
	if (status != 0)
		goto done;
	saved_sandbox = target->navigator_sandbox;
	saved_activation = target->navigator_activation;
	saved_activated = target->navigator_activated;
	saved_relation = target->navigator_relation;
	saved_origin = target->navigator_origin;
	saved_url = target->navigator_url;
	saved_navigator = target->navigator;
	target->navigator = source;
	target->navigator_sandbox = source->sandbox;
	/* Records the navigator's transient and sticky activation before judging the navigation. */
	target->navigator_activation = source->navigation_activation || bind_window_activation_take(source, 0);
	target->navigator_activated = source->navigation_activation;

	/* Falls back to the window's sticky activation (including shared remote activation on top). */
	if (!target->navigator_activated)
		target->navigator_activated = bind_window_activated(source);
	target->navigator_relation = relation;
	target->navigator_origin = wb_buffer_string(&origin);
	target->navigator_url = wb_buffer_string(&url);
	target->navigation_depth++;
	refusal = 0;
	status = prelude_navigation_judge(realm, target, VM_VALUE_UNDEFINED, wb_buffer_string(&href), &refusal);
	target->navigation_depth--;
	target->navigator_sandbox = saved_sandbox;
	target->navigator_activation = saved_activation;
	target->navigator_activated = saved_activated;
	target->navigator_relation = saved_relation;
	target->navigator_origin = saved_origin;
	target->navigator_url = saved_url;
	target->navigator = saved_navigator;
	if (status == 0 && refusal != 0) {
		*result = vm_value_int32(refusal);
		goto done;
	}

	/* Allowed: a javascript: URL, and a local file for a page that is not one, still navigate nowhere. */
	if (status == 0 && (strncmp(wb_buffer_string(&href), "javascript:", 11) == 0 ||
	    (strncmp(wb_buffer_string(&href), "file:", 5) == 0 && strncmp(wb_buffer_string(&page), "file:", 5) != 0)))
		goto done;
	if (status == 0)
		status = bind_window_referrer_url(source, &referrer);
	if (status == 0 && !bind_form_post_take(source, wb_buffer_string(&href), &post))
		goto done;
	if (status == 0)
		status = bind_navigation_rules(source, wb_buffer_string(&href), &rules);
	if (status == 0)
		status = bind_window_request_navigation(target, bind_window_origin(source), wb_buffer_string(&referrer),
		    source->navigation_referrer_policy != 0 ? source->navigation_referrer_policy : bind_window_referrer_policy(source),
		    wb_buffer_string(&href), vm_to_boolean(js_argument(args, count, 2)), rules, post);

	/* A user's activation of the window that asked stands behind it. */
	if (status == 0 && (source->navigation_activation || bind_window_activation_take(source, 0)))
		target->top_navigation_scripted = 0;

done:
	free(rules);
	free(post);
	net_url_release(&place);
	net_url_release(&base_url);
	wb_buffer_release(&text);
	wb_buffer_release(&page);
	wb_buffer_release(&href);
	wb_buffer_release(&origin);
	wb_buffer_release(&url);
	wb_buffer_release(&referrer);
	return status;
}

/* setWindowWrapper(function): the function that makes this window's restricted view of another window. */
static int
prelude_set_window_wrapper(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value wrapper;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	wrapper = js_argument(args, count, 0);
	if (!vm_value_is_callable(wrapper))
		return vm_throw_type_error(realm, "setWindowWrapper: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->window_wrapper = vm_value_as_cell(wrapper);
	return 0;
}

/*
 * download(url, name): saves what a link with the download attribute names (url resolved already; name is the
 * attribute).  Only a window still shown, and not being left, saves.  Reports whether the host took it.
 */
static int
prelude_download(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer url;
	struct wb_buffer name;
	int url_present;
	int name_present;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a window that is still shown, and not being left, saves, and only where the host does. */
	*result = vm_value_boolean(0);
	window = bind_window_of(realm);
	if (window == NULL || window->detached || window->unloading || window->dismissal != 0 || window->host.download == NULL)
		return 0;

	/* The URL and the name, as C strings of their own. */
	wb_buffer_init(&url);
	wb_buffer_init(&name);
	status = prelude_utf8_argument(args, count, 0, &url, &url_present);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 1, &name, &name_present);

	/* The host takes it. */
	if (status == 0 && url_present) {
		error = window->host.download(window->host.context, window, wb_buffer_string(&url), wb_buffer_string(&name));
		*result = vm_value_boolean(error == 0);
	}
	wb_buffer_release(&name);
	wb_buffer_release(&url);
	return status;
}

/* downloads(): whether links with the download attribute are saved here. */
static int
prelude_downloads(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int saves;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window of a host with a download folder. */
	window = bind_window_of(realm);
	saves = 0;
	if (window != NULL && window->host.saves_files != NULL)
		saves = window->host.saves_files(window->host.context);
	*result = vm_value_boolean(saves != 0);
	return 0;
}

/* sandboxFlags(): the window's document's active sandboxing flags (the BIND_SANDBOX_* bits). */
static int
prelude_sandbox_flags(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = vm_value_number((double)bind_window_of(realm)->sandbox);
	return 0;
}

/*
 * Where the window target stands to the window source, for the source's navigations (HTML's allowed by sandboxing to
 * navigate): BIND_NAVIGATOR_SELF for the source itself and its descendants, BIND_NAVIGATOR_TOP for its top-level window
 * (a window of this agent whose parent is of another agent is not one), BIND_NAVIGATOR_OTHER for any other.
 */
static int
prelude_navigator_relation(
	struct vm_realm *realm,
	struct bind_window *source,
	struct bind_window *target,
	int *relation)
{
	struct bind_window *window;
	struct bind_window *parent;
	int status;

	*relation = BIND_NAVIGATOR_SELF;
	if (source == target)
		return 0;
	if (target->parent_global == NULL && !target->remote_framed) {
		*relation = vm_same_object_at(source->top_global, target->realm->global) ? BIND_NAVIGATOR_TOP : BIND_NAVIGATOR_OTHER;
		return 0;
	}
	for (window = target; window->parent_global != NULL; window = parent) {
		status = bind_window_of_global(realm, vm_value_cell(window->parent_global), &parent);
		if (status != 0)
			return status;
		if (parent == NULL || parent == window)
			break;
		if (parent == source)
			return 0;
	}
	*relation = BIND_NAVIGATOR_OTHER;
	return 0;
}

/*
 * A navigation entry called (bind_navigation_entry's function): the function it wraps, with the window whose script
 * called it as the navigator (this window when its own script did, or none of another window).
 */
static int
prelude_navigation_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *source;
	struct vm_function *callee;
	struct wb_buffer origin;
	struct wb_buffer url;
	const char *saved_origin;
	const char *saved_url;
	unsigned saved_sandbox;
	int saved_activation;
	int saved_activated;
	int saved_relation;
	const struct bind_window *saved_navigator;
	int relation;
	int status;

	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	callee = js_builtin_callee(realm);
	source = bind_window_incumbent(realm);
	status = prelude_navigator_relation(realm, source, window, &relation);
	if (status != 0)
		return status;

	/* The navigator's origin and URL, which stay for as long as the call runs. */
	wb_buffer_init(&origin);
	wb_buffer_init(&url);
	status = prelude_navigator_identity(source, &origin, &url);
	if (status != 0) {
		wb_buffer_release(&origin);
		wb_buffer_release(&url);
		return status;
	}
	saved_sandbox = window->navigator_sandbox;
	saved_activation = window->navigator_activation;
	saved_activated = window->navigator_activated;
	saved_relation = window->navigator_relation;
	saved_navigator = window->navigator;
	window->navigator = source;
	saved_origin = window->navigator_origin;
	saved_url = window->navigator_url;
	window->navigator_sandbox = source->sandbox;
	/* Records the navigator's transient and sticky activation before calling the entry. */
	window->navigator_activation = source->navigation_activation || bind_window_activation_take(source, 0);
	window->navigator_activated = source->navigation_activation;

	/* Falls back to the window's sticky activation (including shared remote activation on top). */
	if (!window->navigator_activated)
		window->navigator_activated = bind_window_activated(source);
	window->navigator_relation = relation;
	window->navigator_origin = wb_buffer_string(&origin);
	window->navigator_url = wb_buffer_string(&url);
	window->navigation_depth++;
	status = vm_call(realm, vm_function_now(callee)->data, this_value, args, count, result);
	window->navigation_depth--;
	window->navigator_sandbox = saved_sandbox;
	window->navigator_activation = saved_activation;
	window->navigator_activated = saved_activated;
	window->navigator_relation = saved_relation;
	window->navigator = saved_navigator;
	window->navigator_origin = saved_origin;
	window->navigator_url = saved_url;
	wb_buffer_release(&origin);
	wb_buffer_release(&url);
	return status;
}

/* A window's origin as a navigation judges it ("null" for an opaque one, or one with none) and its document's URL. */
static int
prelude_navigator_identity(
	struct bind_window *window,
	struct wb_buffer *origin,
	struct wb_buffer *url)
{
	int error;

	error = wb_buffer_append_string(origin, bind_window_origin(window)->text);
	if (error != 0)
		return error;
	if (window->document != NULL) {
		error = bind_document_url(window->document, 1, url);
		if (error != 0)
			return error;
	}
	return 0;
}

/* The function an incumbent token is (incumbent()'s): it does nothing, and only its realm is read. */
static int
prelude_incumbent_token(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/*
 * incumbent(): a token of the realm of the script that runs (HTML's incumbent), or null when none does.  An event
 * handler the prelude calls itself keeps the token of the script that set it, and callAs calls it with that realm as
 * the incumbent.  The token is a function made in that realm, which keeps the realm while the token is kept.
 */
static int
prelude_incumbent(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_realm *incumbent;
	struct vm_function *token;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_NULL;
	incumbent = vm_incumbent_realm(realm->heap);
	if (incumbent == NULL)
		return 0;
	token = vm_function_create_native(incumbent, "", 0, prelude_incumbent_token);
	if (token == NULL)
		return ENOMEM;
	*result = vm_value_cell(token);
	return 0;
}

/*
 * callAs(token, f, thisValue, argument...): calls f with the arguments after thisValue, with the realm of the token
 * (incumbent()'s) as the incumbent while no page's script runs in it (HTML's prepare to run a callback); with any other
 * token, f is called as it is.  Reports what f returns, and throws what it throws.
 */
static int
prelude_call_as(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_incumbent_saved saved;
	struct vm_function *token;
	struct vm_realm *incumbent;
	vm_value value;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	incumbent = NULL;
	value = js_argument(args, count, 0);
	if (vm_value_is_object(value) && vm_value_as_cell(value)->type == &vm_function_type) {
		token = vm_function_of(value);
		if (token->native == prelude_incumbent_token)
			incumbent = token->realm;
	}
	if (incumbent != NULL)
		vm_incumbent_enter(realm->heap, incumbent, &saved);
	status = vm_call(
		realm, js_argument(args, count, 1), js_argument(args, count, 2), count > 3 ? &args[3] : NULL,
		count > 3 ? count - 3 : 0, result);
	if (incumbent != NULL)
		vm_incumbent_leave(realm->heap, &saved);
	return status;
}

/* Puts incumbent and callAs on an object of natives. */
static int
prelude_callback_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	status = js_builtin_function(realm, "incumbent", 0, prelude_incumbent, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "incumbent", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setOwnTimer", 2, bind_set_own_timer, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "setOwnTimer", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setOwnPageTimer", 2, bind_set_own_page_timer, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "setOwnPageTimer", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "clearOwnTimer", 1, bind_clear_own_timer, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "clearOwnTimer", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setOwnAnimationFrame", 1, bind_set_own_animation_frame, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "setOwnAnimationFrame", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "callAs", 4, prelude_call_as, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "callAs", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/*
 * navigationEntry(fn): fn as a function that the scripts of any window call to navigate this window, or through this
 * window's proxies a window of another agent (Location's setters and methods).  While it runs,
 * navigationRefusal(kind, url) tells whether the window whose script called it may navigate the window to url.
 */
int
bind_navigation_entry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *function;
	vm_value inner;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &inner);

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	inner = js_argument(args, count, 0);
	if (!vm_value_is_callable(inner)) {
		status = vm_throw_type_error(realm, "navigationEntry: parameter 1 is not a function.");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = js_builtin_function(realm, "", 1, prelude_navigation_call, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	function->data = inner;
	vm_heap_barrier_value(realm->heap, &function->object.cell, inner);
	*result = vm_value_cell(function);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * navigationRefusal(kind, url): why the window whose script called the running navigation entry may not navigate this
 * window (kind undefined), or the window of another agent this window's proxy of that kind is (BIND_REMOTE_*), to url
 * (a string, read against this window's document's URL as the navigation reads it), or 0 when it may.  The refusals
 * (BIND_NAVIGATION_REFUSED_*) are the navigator's sandbox's, the familial one (a window that is not the top-level one, when
 * the navigator's origin is neither its nor any of its ancestors') and the framebusting one (the top-level window of
 * another origin, by an unsandboxed navigator with no user's activation); the console has been told of the last two.
 * A url that is no string is refused wherever it would be judged.
 */
int
bind_navigation_refusal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer place;
	int present;
	int refusal;
	int status;

	UNUSED_PARAMETER(this_value);
	wb_buffer_init(&place);
	status = prelude_utf8_argument(args, count, 1, &place, &present);
	if (status == 0)
		status = prelude_navigation_judge(realm, bind_window_of(realm), js_argument(args, count, 0), present ? wb_buffer_string(&place) : NULL, &refusal);
	wb_buffer_release(&place);
	if (status == 0)
		*result = vm_value_int32(refusal);
	return status;
}

/* What navigationRefusal tells, for the window navigated (or whose proxy of kind is) and the place (NULL: no string). */
static int
prelude_navigation_judge(
	struct vm_realm *realm,
	struct bind_window *window,
	vm_value kind,
	const char *place,
	int *result)
{
	struct wb_buffer origin;
	struct wb_buffer url;
	struct wb_buffer target;
	unsigned sandbox;
	int relation;
	int activation;
	int activated;
	int present;
	int top;
	int refusal;
	size_t mark;
	int status;


	/* Called outside a navigation entry: no other window's script asked, so the window's own sandbox applies to itself. */
	sandbox = window->navigator_sandbox;
	relation = window->navigator_relation;
	activation = window->navigator_activation;
	activated = window->navigator_activated;
	if (window->navigation_depth == 0U) {
		sandbox = window->sandbox;
		relation = BIND_NAVIGATOR_SELF;
		activation = window->navigation_activation || bind_window_activation_take(window, 0);
		activated = window->navigation_activation;

		/* Falls back to the window's sticky activation (including shared remote activation on top). */
		if (!activated)
			activated = bind_window_activated(window);
	}

	/* The navigator's top-level window, or a window that is neither it, a descendant of it nor its top-level window. */
	if (kind == vm_value_int32(BIND_REMOTE_TOP))
		top = 1;
	else if (kind == vm_value_int32(BIND_REMOTE_PARENT))
		top = window->remote_parent_is_top;
	else if (relation == BIND_NAVIGATOR_SELF)
		top = -1;
	else
		top = kind == VM_VALUE_UNDEFINED && relation == BIND_NAVIGATOR_TOP;

	refusal = 0;
	if (sandbox != 0U && top == 0 && (sandbox & BIND_SANDBOX_NAVIGATION) != 0U)
		refusal = BIND_NAVIGATION_REFUSED_OTHER;
	if (sandbox != 0U && top == 1 && (sandbox & BIND_SANDBOX_TOP) != 0U) {
		if ((sandbox & BIND_SANDBOX_TOP_USER) != 0U)
			refusal = BIND_NAVIGATION_REFUSED_TOP;
		else if (!activation)
			refusal = BIND_NAVIGATION_REFUSED_TOP_USER;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &kind);

	/* Another window that is not the top-level one: the navigator must be of the origin of it or of an ancestor of it. */
	if (refusal == 0 && top == 0 && window->navigation_depth != 0U) {
		wb_buffer_init(&target);
		status = prelude_navigation_familial(realm, window, kind, &present, &target);
		if (status == 0 && !present) {
			wb_buffer_init(&origin);
			status = wb_buffer_printf(&origin,
				"Navigation of the frame %s was refused: the frame with URL '%s' that asked for it is of another origin, "
				"and is neither its parent nor its opener.",
				wb_buffer_string(&target), window->navigator_url != NULL ? window->navigator_url : "");
			if (status == 0) {
				bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&origin));
				refusal = BIND_NAVIGATION_REFUSED_FAMILIAL;
			}
			wb_buffer_release(&origin);
		}
		wb_buffer_release(&target);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* An unsandboxed frame with no user's activation may navigate the top-level window of another origin only to a place of its own site. */
	if (refusal == 0 && top == 1 && sandbox == 0U && !activated) {
		wb_buffer_init(&origin);
		wb_buffer_init(&url);
		status = 0;
		if (window->navigation_depth == 0U)
			status = prelude_navigator_identity(window, &origin, &url);
		if (status == 0) {
			if (window->navigation_depth == 0U)
				status = prelude_framebusting(realm, window, kind, place, &origin, &url, &refusal);
			else
				status = prelude_framebusting(realm, window, kind, place, NULL, NULL, &refusal);
		}
		wb_buffer_release(&origin);
		wb_buffer_release(&url);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	*result = refusal;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Tells whether the running navigation entry's navigator is of an origin: by the origins themselves when the navigator
 * is known (the file profile is one origin, and an opaque one is only its copies'), else by the serialization.
 */
static int
prelude_navigator_of_origin(
	const struct bind_window *window,
	const struct bind_origin *origin)
{
	if (window->navigator != NULL)
		return bind_origin_same(bind_window_origin(window->navigator), origin);
	return window->navigator_origin != NULL && strcmp(window->navigator_origin, "null") != 0 &&
	    strcmp(window->navigator_origin, origin->text) == 0;
}

/*
 * Tells whether the origin of the window whose script navigates (the running navigation entry's navigator) is the origin of
 * the window being navigated or of an ancestor of it (*found), for a window that is not the navigator's top-level one.  kind
 * is the window's proxy of it: the parent of this agent's outermost window (BIND_REMOTE_PARENT), a child of this window of
 * another agent (BIND_REMOTE_CHILD), or none, when the window itself is navigated.  The windows that embed this agent's
 * outermost one are known by their origins only.  target_text gets how the console names the window navigated.  An origin
 * that is opaque equals no other.
 */
static int
prelude_navigation_familial(
	struct vm_realm *realm,
	struct bind_window *window,
	vm_value kind,
	int *found,
	struct wb_buffer *target_text)
{
	struct bind_window *root;
	struct bind_window *parent;
	struct wb_buffer url;
	const char *navigator;
	const char *lines;
	const char *end;
	size_t navigator_length;
	size_t length;
	unsigned depth;
	int parent_kind;
	int status;

	/* A navigator of no origin is of none of theirs. */
	*found = 0;
	navigator = window->navigator_origin;
	parent_kind = kind == vm_value_int32(BIND_REMOTE_PARENT);
	if (navigator == NULL || navigator[0] == '\0' || strcmp(navigator, "null") == 0)
		navigator = NULL;
	navigator_length = navigator != NULL ? strlen(navigator) : 0U;

	/* The window itself and its ancestors of this agent (the window of a parent's proxy is already one of them). */
	root = window;
	for (depth = 0; depth < 64U && root->parent_global != NULL; depth++) {
		status = bind_window_of_global(realm, vm_value_cell(root->parent_global), &parent);
		if (status != 0)
			return status;
		if (parent == NULL || parent == root)
			break;
		if (!parent_kind && prelude_navigator_of_origin(window, bind_window_origin(root))) {
			*found = 1;
			return 0;
		}
		root = parent;
	}
	if (!parent_kind && prelude_navigator_of_origin(window, bind_window_origin(root))) {
		*found = 1;
		return 0;
	}

	/* How the console names the window navigated. */
	if (parent_kind && root->embedder_origins.length != 0) {
		lines = (const char *)root->embedder_origins.data;
		end = memchr(lines, '\n', root->embedder_origins.length);
		length = end != NULL ? (size_t)(end - lines) : root->embedder_origins.length;
		status = wb_buffer_printf(target_text, "with origin '%.*s'", (int)length, lines);
	} else if (kind == VM_VALUE_UNDEFINED) {
		wb_buffer_init(&url);
		status = window->document != NULL ? bind_document_url(window->document, 1, &url) : 0;
		if (status == 0)
			status = wb_buffer_printf(target_text, "with URL '%s'", wb_buffer_string(&url));
		wb_buffer_release(&url);
	} else {
		status = wb_buffer_append_string(target_text, "of another origin");
	}
	if (status != 0)
		return status;

	/* The windows of other agents that embed the outermost one (with none, the windows above have all been compared). */
	if (!root->remote_framed || root->embedder_origins.length == 0 || navigator == NULL)
		return 0;
	lines = (const char *)root->embedder_origins.data;
	length = root->embedder_origins.length;
	while (length != 0U) {
		end = memchr(lines, '\n', length);
		if (end == NULL)
			end = lines + length;
		if ((size_t)(end - lines) == navigator_length && memcmp(lines, navigator, navigator_length) == 0) {
			*found = 1;
			return 0;
		}
		if (end == lines + length)
			break;
		length -= (size_t)(end + 1 - lines);
		lines = end + 1;
	}
	return 0;
}

/*
 * Judges a navigation of the top-level window by a frame that is not sandboxed and has had no user's activation
 * (Chromium's framebusting intervention): it is allowed to a top-level window of the frame's own origin, and to a place
 * of the top-level window's origin or of its site (the same scheme and registrable domain).  Otherwise the console is
 * told and *refusal is BIND_NAVIGATION_REFUSED_FRAMEBUST.  target_url is read against the URL of the window's document,
 * as the navigation reads it, so that both go to one place.  A place that is no URL (or none, NULL) is allowed only
 * to a navigator of the top-level window's origin, and nothing is allowed when that origin is not known or is opaque
 * (but to a navigator of this agent of that very origin: the file profile, or a copy of the opaque one).
 * origin and url name the navigator when the window is its own (no navigation entry runs); NULL takes them from the
 * running entry.
 */
static int
prelude_framebusting(
	struct vm_realm *realm,
	struct bind_window *window,
	vm_value kind,
	const char *target_url,
	const struct wb_buffer *origin,
	const struct wb_buffer *url,
	int *refusal)
{
	struct bind_window *root;
	struct bind_window *parent;
	struct wb_buffer top;
	struct wb_buffer named;
	struct wb_buffer text;
	struct net_url base;
	struct net_url place;
	struct net_url home;
	const char *navigator_origin;
	const char *navigator_url;
	const char *top_origin;
	const char *begin;
	const char *one;
	const char *other;
	size_t length;
	size_t last;
	unsigned depth;
	int local;
	int placed;
	int housed;
	int allowed;
	int status;

	/* The navigator's origin and URL (none known: an origin that is no other's). */
	navigator_origin = origin != NULL ? wb_buffer_string(origin) : window->navigator_origin;
	navigator_url = url != NULL ? wb_buffer_string(url) : window->navigator_url;
	if (navigator_origin == NULL || navigator_origin[0] == '\0')
		navigator_origin = "null";
	if (navigator_url == NULL)
		navigator_url = "";

	/* The top-level window's origin: the window's own, or the last of those that embed a frame of another agent (none known: empty). */
	wb_buffer_init(&top);
	wb_buffer_init(&named);
	wb_buffer_init(&text);
	memset(&base, 0, sizeof(base));
	memset(&place, 0, sizeof(place));
	memset(&home, 0, sizeof(home));
	status = 0;
	local = 0;
	if (kind == vm_value_int32(BIND_REMOTE_TOP) || kind == vm_value_int32(BIND_REMOTE_PARENT)) {
		root = window;
		for (depth = 0; depth < 64U && !root->remote_framed && root->parent_global != NULL; depth++) {
			status = bind_window_of_global(realm, vm_value_cell(root->parent_global), &parent);
			if (status != 0)
				goto done;
			if (parent == NULL || parent == root)
				break;
			root = parent;
		}
		if (root->remote_framed && root->embedder_origins.length != 0) {
			/* The last line. */
			begin = (const char *)root->embedder_origins.data;
			length = root->embedder_origins.length;
			if (begin[length - 1U] == '\n')
				length--;
			last = length;
			while (last > 0U && begin[last - 1U] != '\n')
				last--;
			status = wb_buffer_append(&top, begin + last, length - last);
		}
	} else {
		/* The window itself, which the console names by its document's URL. */
		status = prelude_navigator_identity(window, &top, &named);
		local = 1;
	}
	if (status != 0)
		goto done;
	top_origin = wb_buffer_string(&top);

	/* The same origin as the top-level window: allowed (of this agent, judged by the origins themselves). */
	if (local && origin == NULL)
		allowed = prelude_navigator_of_origin(window, bind_window_origin(window));
	else
		allowed = top_origin[0] != '\0' && strcmp(navigator_origin, "null") != 0 && strcmp(navigator_origin, top_origin) == 0;

	/* The place, against the window's document's URL (the base the navigation takes). */
	placed = 0;
	if (!allowed && target_url != NULL && window->document != NULL) {
		status = bind_document_url(window->document, 1, &text);
		if (status == 0)
			status = net_url_parse(wb_buffer_string(&text), text.length, NULL, &base);
		if (status == 0)
			status = net_url_parse(target_url, strlen(target_url), &base, &place);
		else if (status != ENOMEM)
			status = net_url_parse(target_url, strlen(target_url), NULL, &place);
		if (status == 0)
			placed = 1;
		else if (status != ENOMEM)
			status = 0;
		wb_buffer_clear(&text);
	}

	/* A place of the top-level window's origin: allowed. */
	if (!allowed && status == 0 && placed && top_origin[0] != '\0') {
		status = net_url_component(&place, NET_URL_ORIGIN, &text);
		if (status == 0 && strcmp(wb_buffer_string(&text), "null") != 0 && strcmp(wb_buffer_string(&text), top_origin) == 0)
			allowed = 1;
	}

	/* A place of its site (the same scheme and registrable domain): allowed. */
	housed = 0;
	if (!allowed && status == 0 && placed && top_origin[0] != '\0') {
		status = net_url_parse(top_origin, strlen(top_origin), NULL, &home);
		if (status == 0)
			housed = 1;
		else if (status != ENOMEM)
			status = 0;
	}
	if (!allowed && status == 0 && housed && place.scheme != NULL && home.scheme != NULL && place.host != NULL && home.host != NULL &&
	    strcmp(place.scheme, home.scheme) == 0 && webauthn_host_is_domain(place.host) && webauthn_host_is_domain(home.host)) {
		one = webauthn_registrable_domain(place.host);
		other = webauthn_registrable_domain(home.host);
		if (one != NULL && other != NULL && strcmp(one, other) == 0)
			allowed = 1;
	}
	if (status != 0 || allowed)
		goto done;

	/* Refused: the console says why. */
	wb_buffer_clear(&text);
	status = wb_buffer_printf(&text,
		"Navigation of the top-level frame with %s '%s' was refused: the frame with URL '%s' that asked for it is of another "
		"origin, and the user has not acted on it.",
		local ? "URL" : "origin", local ? wb_buffer_string(&named) : top_origin, navigator_url);
	if (status == 0) {
		bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&text));
		*refusal = BIND_NAVIGATION_REFUSED_FRAMEBUST;
	}

done:
	net_url_release(&base);
	net_url_release(&place);
	net_url_release(&home);
	wb_buffer_release(&text);
	wb_buffer_release(&named);
	wb_buffer_release(&top);
	return status;
}

/*
 * setNavigationActivation(on, policy): whether this window's script now navigates another on a user's activation,
 * and the referrer policy (a token) of the hyperlink it follows then.
 */
static int
prelude_set_navigation_activation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer policy;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	window->navigation_activation = js_argument(args, count, 0) == VM_VALUE_TRUE;

	/* The hyperlink's referrer policy, if it named a known one. */
	window->navigation_referrer_policy = 0;
	wb_buffer_init(&policy);
	status = prelude_utf8_argument(args, count, 1, &policy, &present);
	if (status == 0 && present)
		window->navigation_referrer_policy = net_referrer_policy_parse(wb_buffer_string(&policy), policy.length, NET_REFERRER_PARSE_TOKEN);
	wb_buffer_release(&policy);
	return status;
}

/* takeActivation(consume): whether this window has transient activation; with consume true, one it has is used up. */
static int
prelude_take_activation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(bind_window_activation_take(bind_window_of(realm), js_argument(args, count, 0) == VM_VALUE_TRUE));
	return 0;
}

/* activated(): whether the window has had a user's activation (sticky activation). */
static int
prelude_activated(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int activated;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Succeeded: whether the window, or for the top-level window a frame of another agent, has had one. */
	window = bind_window_of(realm);
	activated = bind_window_activated(window);
	*result = vm_value_boolean(activated);
	return 0;
}

/* openPicker(element): asks the host to open the element's picker (an element that has none opens nothing). */
static int
prelude_open_picker(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an element has a picker. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "openPicker: parameter 1 is not an element.");

	/* The page draws the picker; a host without one opens nothing. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (window->host.open_picker == NULL)
		return 0;
	status = window->host.open_picker(window->host.context, (struct dom_element *)node);
	return status;
}

/* inputFiles(element): the FileList a file input keeps, or null when none was made for it. */
static int
prelude_input_files(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_node *node;

	UNUSED_PARAMETER(this_value);

	/* Only an element holds files. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "inputFiles: parameter 1 is not an element.");

	/* An element without a list gives null. */
	element = (struct dom_element *)node;
	*result = VM_VALUE_NULL;
	if (element->control != NULL && element->control->files != NULL)
		*result = vm_value_cell(element->control->files);

	/* Succeeded: the list or null. */
	return 0;
}

/* setInputFiles(element, list, count, name): keeps a file input's FileList (or null), the number of its files and the first one's name. */
static int
prelude_set_input_files(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *files;
	struct dom_node *node;
	struct wb_units name;
	double number;
	vm_value list;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an element holds files. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "setInputFiles: parameter 1 is not an element.");

	/* How many files the list holds. */
	status = vm_to_number(realm, js_argument(args, count, 2), &number);
	if (status != 0)
		return status;
	if (!(number >= 0.0))
		return vm_throw_type_error(realm, "setInputFiles: parameter 3 is not a count.");

	/* The first file's name. */
	wb_units_init(&name);
	status = prelude_form_units(realm, js_argument(args, count, 3), &name);
	if (status != 0) {
		wb_units_release(&name);
		return status;
	}

	/* The list, taken after the conversions, which may move objects. */
	files = NULL;
	list = js_argument(args, count, 1);
	if (vm_value_is_object(list))
		files = vm_object_of(list);

	/* The input keeps it. */
	status = dom_input_set_files((struct dom_element *)node, files, (size_t)number, name.data, name.length);
	wb_units_release(&name);
	if (status != 0)
		return status;

	/* Succeeded: the input holds the files. */
	return 0;
}

/* showValidation(element, message): asks the host of the element's window to show why the control is invalid. */
static int
prelude_show_validation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *home;
	struct dom_node *node;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an element of a window's document is asked of that window's host. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "showValidation: parameter 1 is not an element.");
	home = node->document->view;
	if (home == NULL || home->detached || home->document != node->document || home->host.validation_message == NULL)
		return 0;

	/* The message's units. */
	wb_units_init(&units);
	status = prelude_form_units(realm, js_argument(args, count, 1), &units);
	if (status == 0)
		status = home->host.validation_message(home->host.context, (struct dom_element *)node, units.data, units.length);
	wb_units_release(&units);
	return status;
}

/* crossOriginFrame(): whether this window is a frame whose origin is not the top-level window's. */
static int
prelude_cross_origin_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *root;
	struct bind_window *parent;
	const char *lines;
	const char *origin;
	size_t length;
	size_t start;
	unsigned depth;
	int cross;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The outermost window of this agent. */
	window = bind_window_of(realm);
	root = window;
	for (depth = 0; depth < 64U && !root->remote_framed && root->parent_global != NULL; depth++) {
		status = bind_window_of_global(realm, vm_value_cell(root->parent_global), &parent);
		if (status != 0)
			return status;
		if (parent == NULL || parent == root)
			break;
		root = parent;
	}

	/* Of another agent's page, the top-level window is known by its origin only: the last line of those that embed. */
	cross = 0;
	if (root->remote_framed) {
		lines = (const char *)root->embedder_origins.data;
		length = root->embedder_origins.length;
		if (length != 0U && lines[length - 1U] == '\n')
			length--;
		start = length;
		while (start > 0U && lines[start - 1U] != '\n')
			start--;
		origin = bind_window_origin(window)->text;
		cross = strcmp(origin, "null") == 0 || strlen(origin) != length - start ||
		    length == start || memcmp(origin, lines + start, length - start) != 0;
	} else if (root != window) {
		cross = !bind_origin_same(bind_window_origin(window), bind_window_origin(root));
	}

	/* Succeeded. */
	*result = vm_value_boolean(cross);
	return 0;
}

/* isOpaque(): whether this window's document has an opaque origin (a sandboxed frame without allow-same-origin). */
static int
prelude_is_opaque(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = vm_value_boolean(bind_window_of(realm)->opaque != 0);
	return 0;
}

/* hidesURL(): whether this window's referrer policy keeps its document's URL from every request it makes (no-referrer or origin). */
static int
prelude_hides_url(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int policy;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	policy = bind_window_referrer_policy(bind_window_of(realm));
	*result = vm_value_boolean(policy == NET_REFERRER_NO_REFERRER || policy == NET_REFERRER_ORIGIN);
	return 0;
}

/* frameRemoved(): whether this window's frame element is leaving its document (the page around it stays), before the window goes. */
static int
prelude_frame_removed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	*result = vm_value_boolean(window->removed && !window->detached);
	return 0;
}

/* callerURL(): the URL of the page's script whose call led here, on any realm's stack, or undefined for none. */
static int
prelude_caller_url(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_script_source *script;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	script = vm_script_source_of(vm_calling_source(realm->heap));
	if (script != NULL && script->url != NULL)
		*result = vm_value_cell(script->url);
	return 0;
}

/* leavingDocument(): whether this window's document is being left (its unload counter is not zero). */
static int
prelude_leaving_document(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	*result = vm_value_boolean(window->unloading || window->unload_depth != 0U);
	return 0;
}

/*
 * askUnload(on): a frame's documents hear beforeunload now, for the navigation its script is about to make (on true);
 * or that navigation was not made after all, and the next one asks again (on false).  Nothing for a top-level window
 * or a frame of another agent.
 */
static int
prelude_ask_unload(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (!vm_to_boolean(js_argument(args, count, 0))) {
		window->unload_asked = 0;
		return 0;
	}
	if (window->frame == NULL || window->detached || window->host.before_unload == NULL)
		return 0;
	status = window->host.before_unload(window->host.context, window);
	if (status != 0)
		return status;

	/* Succeeded: the scan that starts the load asks no more. */
	window->unload_asked = 1;
	return 0;
}

/* secureContext(): whether this window's document is in a secure context. */
static int
prelude_secure_context(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = vm_value_boolean(!bind_window_of(realm)->insecure);
	return 0;
}

/* origin(): the serialization of this window's document's origin ("null" for an opaque one and for local files). */
static int
prelude_origin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_origin *origin;
	struct vm_string *string;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	origin = bind_window_origin(bind_window_of(realm));
	string = vm_string_from_utf8(realm->heap, origin->text, strlen(origin->text));
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/* ownsURL(url): whether the URL is of this window's document's origin's own (a data: or blob: URL, a file of the file profile, a web URL of its origin). */
static int
prelude_owns_url(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer url;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	wb_buffer_init(&url);
	status = prelude_utf8_argument(args, count, 0, &url, &present);
	if (status != 0) {
		wb_buffer_release(&url);
		return status;
	}
	*result = vm_value_boolean(present && bind_origin_owns_url(bind_window_origin(bind_window_of(realm)), wb_buffer_string(&url)));
	wb_buffer_release(&url);
	return 0;
}

/* setAnimationHook(function): the function bind_animation_sync calls (op, element, name, delay, duration, iterations). */
static int
prelude_set_animation_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setAnimationHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->animation_hook = vm_value_as_cell(hook);
	return 0;
}

/*
 * selectionChanged(range, backward, paint): the Range the document's
 * selection holds now (null when it is empty), and whether what is painted
 * of it changes.  The page paints again too when the last paint drew the
 * selection somewhere else than it is now (bind_selection_drawn).
 */
static int
prelude_selection_changed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	vm_value range;
	int backward;
	int paint;
	int found;

	/* The range the selection holds, kept for the engine to read its points. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	range = js_argument(args, count, 0);
	window->selection_range = NULL;
	if (vm_value_is_object(range))
		window->selection_range = vm_value_as_cell(range);
	window->selection_backward = vm_to_boolean(js_argument(args, count, 1));

	/* The page paints it again when what it shows of it changes. */
	paint = vm_to_boolean(js_argument(args, count, 2));

	/* And when what was drawn is not where the selection now is (a script may have moved its Range with no word). */
	if (!paint && window->selection_drawn) {
		found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
		if (!found) {
			paint = 1;
		} else if (start != window->selection_drawn_start ||
			   end != window->selection_drawn_end ||
			   start_offset != window->selection_drawn_start_offset ||
			   end_offset != window->selection_drawn_end_offset) {
			paint = 1;
		}
	}
	if (paint && window->host.selection_changed != NULL)
		window->host.selection_changed(window->host.context);
	return 0;
}

/* compositionChanged(range): the live Range of the text an input method composes in an editing host (null when none is), which a paint underlines. */
static int
prelude_composition_changed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value range;
	int object;

	/* The range, kept for the engine to read its points. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	range = js_argument(args, count, 0);
	window->composition_range = NULL;
	object = vm_value_is_object(range);
	if (object)
		window->composition_range = vm_value_as_cell(range);

	/* The page paints its line again. */
	if (window->host.selection_changed != NULL)
		window->host.selection_changed(window->host.context);
	return 0;
}

/* setSelectionHook(function): the function bind_selection_place, bind_selection_text, bind_selection_point and bind_selection_focused call (what, node, offset, hit, how). */
static int
prelude_set_selection_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	/* Only a function can be called later. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setSelectionHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->selection_hook = vm_value_as_cell(hook);
	return 0;
}

/* setEditingHook(function): the function the edits of an editing host call (what, host, edit or move or count, text or extend or count, extra). */
static int
prelude_set_editing_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;
	int callable;

	/* Only a function can be called later. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	callable = vm_value_is_callable(hook);
	if (!callable)
		return vm_throw_type_error(realm, "setEditingHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->editing_hook = vm_value_as_cell(hook);
	return 0;
}

/*
 * controlRestore(element, at, count, text, start, end, backward, serial):
 * gives a text control back the part of its value an undo or a redo changes
 * (bind_host.control_restore).
 */
static int
prelude_control_restore(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct wb_units units;
	double number[5];
	static const unsigned places[5] = { 1U, 2U, 4U, 5U, 7U };
	unsigned index;
	int backward;
	int status;

	/* Only an element of a host that has an undo is given anything. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT || window->host.control_restore == NULL)
		return 0;

	/* The place, the count, the selection and the serial, which are offsets the history kept. */
	for (index = 0; index < 5U; index++) {
		status = vm_to_number(realm, js_argument(args, count, places[index]), &number[index]);
		if (status != 0)
			return status;
		if (!(number[index] >= 0.0) || number[index] > 4294967295.0)
			return 0;
	}
	backward = vm_to_boolean(js_argument(args, count, 6));

	/* The text given back. */
	wb_units_init(&units);
	status = prelude_form_units(realm, js_argument(args, count, 3), &units);
	if (status == 0) {
		status = window->host.control_restore(window->host.context, (struct dom_element *)node, (size_t)number[0], (size_t)number[1],
		    units.data, units.length, (size_t)number[2], (size_t)number[3], backward, (uint32_t)number[4]);
	}
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the control has the value, or takes none. */
	return 0;
}

/* removals(element): a number that grows each time the element, or what it is in, is taken out of its document. */
static int
prelude_removals(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct dom_node *node;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Only an element counts them. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* Succeeded: its count. */
	*result = vm_value_number((double)((const struct dom_element *)node)->child_epoch);
	return 0;
}

/*
 * Records one edit of a text control in its window's history.
 */
int
bind_undo_note(
	struct bind_window *window,
	struct dom_element *element,
	int kind,
	size_t at,
	const uint16_t *removed,
	size_t removed_length,
	const uint16_t *inserted,
	size_t inserted_length,
	size_t start,
	size_t end,
	int backward,
	uint32_t serial,
	int open)
{
	/* The text of a string of no units. */
	static const uint16_t empty[1] = { 0 };
	vm_value arguments[PRELUDE_EDITING_NOTE_ARGUMENTS];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* A window without the hook keeps no history. */
	if (window == NULL || window->detached || window->editing_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < PRELUDE_EDITING_NOTE_ARGUMENTS; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, PRELUDE_EDITING_NOTE_ARGUMENTS);
	vm_pin_local(window->realm->heap, &returned);

	/* The element, and the two texts of the edit. */
	arguments[0] = vm_value_int32(PRELUDE_EDITING_NOTE);
	status = bind_wrap(window, &element->node, &arguments[1]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = bind_units(window->realm, removed_length == 0 ? empty : removed, removed_length, &arguments[4]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = bind_units(window->realm, inserted_length == 0 ? empty : inserted, inserted_length, &arguments[5]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Where it was made, and what it found. */
	arguments[2] = vm_value_int32(kind);
	arguments[3] = vm_value_number((double)at);
	arguments[6] = vm_value_number((double)start);
	arguments[7] = vm_value_number((double)end);
	arguments[8] = vm_value_boolean(backward);
	arguments[9] = vm_value_number((double)serial);
	arguments[10] = vm_value_boolean(open);

	/* The hook (one that threw is reported and records nothing). */
	status = vm_call(window->realm, vm_value_cell(window->editing_hook), VM_VALUE_UNDEFINED, arguments, PRELUDE_EDITING_NOTE_ARGUMENTS, &returned);
	if (status != 0) {
		status = bind_callback_status(window, status, "the editing");
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Succeeded: the history holds the edit. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * The element whose edit the next undo or redo of a window takes.
 */
int
bind_undo_next(
	struct bind_window *window,
	struct dom_document *document,
	int redo,
	struct dom_element **element)
{
	vm_value returned;
	struct dom_node *node;
	int called;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	*element = NULL;
	if (window == NULL)
		return 0;
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* The hook answers the element, or null. */
	status = prelude_editing_call(window, &document->node, PRELUDE_EDITING_HISTORY, redo, VM_VALUE_UNDEFINED, VM_VALUE_UNDEFINED, &returned, &called);
	if (status != 0 || !called)
		return vm_pin_return(window->realm->heap, mark, status);
	node = bind_node_of(returned);
	if (node != NULL && node->type == DOM_ELEMENT)
		*element = (struct dom_element *)node;

	/* Succeeded: the element, or none. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Takes back the next edit of a window's history, or makes it again.
 */
int
bind_undo_apply(
	struct bind_window *window,
	struct dom_element *element,
	int redo,
	int *applied)
{
	vm_value returned;
	int called;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	*applied = 0;
	if (window == NULL)
		return 0;
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* The hook answers the element the edit was of, or null when another came next. */
	status = prelude_editing_call(window, &element->node, PRELUDE_EDITING_RESTORE, redo, VM_VALUE_UNDEFINED, VM_VALUE_UNDEFINED, &returned, &called);
	if (status != 0 || !called)
		return vm_pin_return(window->realm->heap, mark, status);
	if (bind_node_of(returned) != NULL)
		*applied = 1;

	/* Succeeded: the history is moved on. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * The StaticRange an edit of an editing host would reach.
 */
int
bind_editing_target(
	struct bind_window *window,
	struct dom_node *host,
	int edit,
	struct vm_cell **range)
{
	int status;

	/* The hook's answer: a range, or nothing when the selection is not the host's. */
	status = prelude_editing_range(window, host, PRELUDE_EDITING_TARGET, edit, VM_VALUE_UNDEFINED, VM_VALUE_UNDEFINED, range);
	if (status != 0)
		return status;

	/* Succeeded: the range, if there is one. */
	return 0;
}

/*
 * The node a StaticRange the editing hook made starts at.
 */
int
bind_editing_range_start(
	struct bind_window *window,
	struct dom_node *host,
	struct vm_cell *range,
	struct dom_node **start)
{
	vm_value returned;
	int called;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(host->document->heap);
	vm_pin_local(host->document->heap, &returned);

	/* The hook answers from what it keeps of the range, which a page's property on the object cannot change. */
	*start = NULL;
	status = prelude_editing_call(window, host, PRELUDE_EDITING_RANGE_START, 0, vm_value_cell(range), VM_VALUE_UNDEFINED, &returned, &called);
	if (status != 0 || !called)
		return vm_pin_return(host->document->heap, mark, status);
	*start = bind_node_of(returned);

	/* Succeeded: the node, or none. */
	return vm_pin_return(host->document->heap, mark, 0);
}

/*
 * The StaticRange of what an update of an input method's composition would
 * replace, which is selected first.
 */
int
bind_editing_composing_target(
	struct bind_window *window,
	struct dom_node *host,
	int first,
	struct vm_cell **range)
{
	int status;

	/* The hook's answer: a range, or nothing when the selection is not the host's. */
	status = prelude_editing_range(window, host, PRELUDE_EDITING_COMPOSE_TARGET, first, VM_VALUE_UNDEFINED, VM_VALUE_UNDEFINED, range);
	if (status != 0)
		return status;

	/* Succeeded: the range, if there is one. */
	return 0;
}

/*
 * Puts an input method's composed text into an editing host.
 */
int
bind_editing_compose(
	struct bind_window *window,
	struct dom_node *host,
	const uint16_t *data,
	size_t length,
	size_t begin,
	size_t cursor,
	int over,
	int *changed)
{
	vm_value text;
	vm_value placed;
	vm_value returned;
	int called;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);
	vm_pin_local(window->realm->heap, &text);

	/* The text composed. */
	*changed = 0;
	status = bind_units(window->realm, data, length, &text);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* A committed text is told no cursor: the caret stands at begin. */
	placed = VM_VALUE_UNDEFINED;
	if (!over)
		placed = vm_value_int32((int32_t)cursor);

	/* The change, and whether one was made; the cursor's ends are within the text. */
	status = prelude_editing_call(window, host, PRELUDE_EDITING_COMPOSE, (int)begin, text, placed, &returned, &called);
	if (status != 0 || !called)
		return vm_pin_return(window->realm->heap, mark, status);
	*changed = vm_to_boolean(returned);

	/* Succeeded: the document holds the composed text. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * The StaticRange an input method's deletion around the caret would reach.
 */
int
bind_editing_around(
	struct bind_window *window,
	struct dom_node *host,
	uint32_t before,
	uint32_t after,
	int composing,
	struct vm_cell **range)
{
	vm_value counted;
	int status;

	/* A count past any text is the whole of it. */
	if (before > INT32_MAX)
		before = INT32_MAX;
	if (after > INT32_MAX)
		after = INT32_MAX;

	/* The hook's answer: a range, or nothing when there is nothing to delete. */
	counted = vm_value_int32((int32_t)after);
	status = prelude_editing_range(window, host, PRELUDE_EDITING_AROUND_TARGET, (int)before, counted, vm_value_boolean(composing), range);
	if (status != 0)
		return status;

	/* Succeeded: the range, if there is one. */
	return 0;
}

/*
 * Makes an input method's deletion around the caret.
 */
int
bind_editing_remove_around(
	struct bind_window *window,
	struct dom_node *host,
	uint32_t before,
	uint32_t after,
	int composing,
	int *changed)
{
	vm_value counted;
	vm_value returned;
	int called;
	size_t mark;
	int status;

	/* A count past any text is the whole of it. */
	*changed = 0;
	if (before > INT32_MAX)
		before = INT32_MAX;
	if (after > INT32_MAX)
		after = INT32_MAX;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(host->document->heap);
	vm_pin_local(host->document->heap, &returned);

	/* The change, and whether one was made. */
	counted = vm_value_int32((int32_t)after);
	status = prelude_editing_call(window, host, PRELUDE_EDITING_AROUND, (int)before, counted, vm_value_boolean(composing), &returned, &called);
	if (status != 0 || !called)
		return vm_pin_return(host->document->heap, mark, status);
	*changed = vm_to_boolean(returned);

	/* Succeeded: the document holds the deletion. */
	return vm_pin_return(host->document->heap, mark, 0);
}

/*
 * The start and end of the text an input method composes in an editing host of
 * the window, while the window holds it.
 */
int
bind_composition_points(
	struct bind_window *window,
	struct dom_node **start,
	uint32_t *start_offset,
	struct dom_node **end,
	uint32_t *end_offset)
{
	int found;

	/* A composition that holds a range. */
	if (window == NULL || window->detached || window->composition_range == NULL)
		return 0;
	found = bind_range_points(window->composition_range, start, start_offset, end, end_offset);

	/* The points, or none. */
	return found;
}

/*
 * Forgets the composed text of a window, which is painted without its line.
 */
void
bind_composition_clear(
	struct bind_window *window)
{
	/* A window without one has nothing to forget. */
	if (window == NULL || window->composition_range == NULL)
		return;
	window->composition_range = NULL;
	if (window->host.selection_changed != NULL)
		window->host.selection_changed(window->host.context);
}

/*
 * Makes an edit of an editing host.
 */
int
bind_editing_apply(
	struct bind_window *window,
	struct dom_node *host,
	int edit,
	const uint16_t *data,
	size_t length,
	int *changed)
{
	vm_value text;
	vm_value returned;
	int called;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(host->document->heap);
	vm_pin_local(host->document->heap, &returned);
	vm_pin_local(host->document->heap, &text);

	/* The text of an insert. */
	*changed = 0;
	text = VM_VALUE_UNDEFINED;
	if (data != NULL) {
		status = bind_units(window->realm, data, length, &text);
		if (status != 0)
			return vm_pin_return(host->document->heap, mark, status);
	}

	/* The change, and whether it was made. */
	status = prelude_editing_call(window, host, PRELUDE_EDITING_APPLY, edit, text, VM_VALUE_UNDEFINED, &returned, &called);
	if (status != 0 || !called)
		return vm_pin_return(host->document->heap, mark, status);
	*changed = vm_to_boolean(returned);

	/* Succeeded: the document holds the edit. */
	return vm_pin_return(host->document->heap, mark, 0);
}

/*
 * Moves the caret of an editing host, or with extend the selection's focus.
 */
int
bind_editing_move(
	struct bind_window *window,
	struct dom_node *host,
	int move,
	int extend,
	int *moved)
{
	vm_value returned;
	int called;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(host->document->heap);
	vm_pin_local(host->document->heap, &returned);

	/* The move, and whether the selection was the host's to move. */
	*moved = 0;
	status = prelude_editing_call(window, host, PRELUDE_EDITING_MOVE, move, vm_value_boolean(extend), VM_VALUE_UNDEFINED, &returned, &called);
	if (status != 0 || !called)
		return vm_pin_return(host->document->heap, mark, status);
	*moved = vm_to_boolean(returned);

	/* Succeeded: the selection moved, or was not the host's. */
	return vm_pin_return(host->document->heap, mark, 0);
}

/*
 * The start and end of the window's selection, while it is in its document
 * (in the tree of the document or in one of its shadow trees; the two ends
 * are always in one tree).
 */
int
bind_selection_points(
	struct bind_window *window,
	struct dom_node **start,
	uint32_t *start_offset,
	struct dom_node **end,
	uint32_t *end_offset,
	int *backward)
{
	int found;

	/* A selection that holds a range. */
	if (window == NULL || window->detached || window->selection_range == NULL || window->document == NULL)
		return 0;
	found = bind_range_points(window->selection_range, start, start_offset, end, end_offset);
	if (!found)
		return 0;

	/* One a script moved out of the document no longer counts. */
	found = dom_is_connected(*start);
	if (!found)
		return 0;

	/* Which end the focus is at. */
	*backward = window->selection_backward;

	/* Succeeded: the selection's ends. */
	return 1;
}

/*
 * Keeps what a paint of the window's document drew of its selection: the
 * ends drawn, or nothing (start NULL).
 */
void
bind_selection_drawn(
	struct bind_window *window,
	const struct dom_node *start,
	uint32_t start_offset,
	const struct dom_node *end,
	uint32_t end_offset)
{
	/* A window without one keeps nothing. */
	if (window == NULL)
		return;

	/* The ends, compared later and never followed. */
	window->selection_drawn = start != NULL;
	window->selection_drawn_start = start;
	window->selection_drawn_end = end;
	window->selection_drawn_start_offset = start_offset;
	window->selection_drawn_end_offset = end_offset;
}

/*
 * Puts the caret of the window's selection at a point, or empties the
 * selection (node NULL).
 */
int
bind_selection_place(
	struct bind_window *window,
	struct dom_node *node,
	uint32_t offset)
{
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* Without the prelude's hook there is no selection to move. */
	if (window == NULL || window->detached || window->selection_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 3U);
	vm_pin_local(window->realm->heap, &returned);

	/* The point, as the hook takes it. */
	arguments[0] = vm_value_int32(0);
	arguments[1] = VM_VALUE_NULL;
	if (node != NULL) {
		status = bind_wrap(window, node, &arguments[1]);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}
	arguments[2] = vm_value_number((double)offset);

	/* The hook, and the microtasks its events left. */
	status = vm_call(window->realm, vm_value_cell(window->selection_hook), VM_VALUE_UNDEFINED, arguments, 3U, &returned);
	status = bind_callback_status(window, status, "the selection");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = bind_checkpoint(window);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Makes the window's selection run from one point to another, telling
 * selectionchange as any change does.
 */
int
bind_selection_span(
	struct bind_window *window,
	struct dom_node *start,
	uint32_t start_offset,
	struct dom_node *end,
	uint32_t end_offset)
{
	vm_value arguments[5];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* Without the prelude's hook there is no selection to move. */
	if (window == NULL || window->detached || window->selection_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 5U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 5U);
	vm_pin_local(window->realm->heap, &returned);

	/* The two points, as the hook takes them. */
	arguments[0] = vm_value_int32(4);
	status = bind_wrap(window, start, &arguments[1]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[2] = vm_value_number((double)start_offset);
	status = bind_wrap(window, end, &arguments[3]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[4] = vm_value_number((double)end_offset);

	/* The hook, and the microtasks its events left. */
	status = vm_call(window->realm, vm_value_cell(window->selection_hook), VM_VALUE_UNDEFINED, arguments, 5U, &returned);
	status = bind_callback_status(window, status, "the selection");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = bind_checkpoint(window);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Tells the window's selection that an element gets the focus, just before
 * the element's focus event is fired: an editing host gets a caret.
 */
int
bind_selection_focused(
	struct bind_window *window,
	struct dom_node *node)
{
	vm_value arguments[2];
	vm_value returned;
	size_t mark;
	int status;

	/* Without the prelude's hook there is no selection to move. */
	if (window == NULL || window->detached || window->selection_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 2U);
	vm_pin_local(window->realm->heap, &returned);

	/* The element, as the hook takes it. */
	arguments[0] = vm_value_int32(3);
	status = bind_wrap(window, node, &arguments[1]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The hook (one that threw is reported and leaves the selection as it is). */
	status = vm_call(window->realm, vm_value_cell(window->selection_hook), VM_VALUE_UNDEFINED, arguments, 2U, &returned);
	status = bind_callback_status(window, status, "the selection");

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Appends the text of the window's selection to text.
 */
int
bind_selection_text(
	struct bind_window *window,
	struct wb_units *text)
{
	vm_value arguments[1];
	vm_value returned;
	size_t mark;
	int status;

	/* Without the prelude's hook there is no text to give. */
	if (window == NULL || window->detached || window->selection_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* The hook's answer (one that threw is reported and gives nothing). */
	arguments[0] = vm_value_int32(1);
	status = vm_call(window->realm, vm_value_cell(window->selection_hook), VM_VALUE_UNDEFINED, arguments, 1U, &returned);
	if (status != 0) {
		status = bind_callback_status(window, status, "the selection");
		return vm_pin_return(window->realm->heap, mark, status);
	}
	if (!vm_value_is_string(returned))
		return vm_pin_return(window->realm->heap, mark, 0);

	/* Succeeded: the text is appended. */
	status = vm_string_append_units((struct vm_string *)vm_value_as_cell(returned), text);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Selects with the pointer at a point of the document (the prelude's
 * selection-pointer.js): how is BIND_SELECT_START (with BIND_SELECT_KEEP,
 * BIND_SELECT_WORD, BIND_SELECT_PARAGRAPH or BIND_SELECT_EXTEND for a press),
 * BIND_SELECT_EXTEND or BIND_SELECT_DROP, and hit is the node the pointer is
 * on.  *answer is what came of it, a BIND_SELECT_*.
 */
int
bind_selection_point(
	struct bind_window *window,
	struct dom_node *node,
	uint32_t offset,
	struct dom_node *hit,
	int how,
	int *answer)
{
	vm_value arguments[5];
	vm_value returned;
	int number;
	size_t mark;
	size_t slot;
	int status;

	/* Without the prelude's hook nothing is selected. */
	*answer = BIND_SELECT_REFUSED;
	if (window == NULL || window->detached || window->selection_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 5U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 5U);
	vm_pin_local(window->realm->heap, &returned);

	/* The point and the node under the pointer, as the hook takes them. */
	arguments[0] = vm_value_int32(2);
	status = bind_wrap(window, node, &arguments[1]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[2] = vm_value_number((double)offset);
	status = bind_wrap(window, hit, &arguments[3]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[4] = vm_value_int32(how);

	/* The hook, which fires selectstart and moves the selection. */
	status = vm_call(window->realm, vm_value_cell(window->selection_hook), VM_VALUE_UNDEFINED, arguments, 5U, &returned);
	if (status != 0) {
		status = bind_callback_status(window, status, "the selection");
		return vm_pin_return(window->realm->heap, mark, status);
	}
	number = vm_value_is_number(returned);
	if (number)
		*answer = (int)vm_value_as_number(returned);

	/* Succeeded: the microtasks the events left are run. */
	status = bind_checkpoint(window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* setTransitionHook(function): the function the transition events call (op, element, name, property, delay, duration). */
static int
prelude_set_transition_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setTransitionHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->transition_hook = vm_value_as_cell(hook);
	return 0;
}

/*
 * frameTime(): the time of the frame whose rendering update runs now (milliseconds of the window's clock), or -1 outside one.  The
 * animations and transitions a layout begins in an update start at its frame's time; ones a layout begins elsewhere wait for the next frame.
 */
static int
prelude_frame_time(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	*result = vm_value_number(window->rendering_active && !window->detached ? window->now : -1.0);
	return 0;
}

/* animationCatchUp(): brings the page's animations to the window's time, before an animation event a timer sends (in no frame's update). */
static int
prelude_animation_catch_up(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (!window->rendering_active && !window->detached)
		bind_window_animation_catch_up(window);
	return 0;
}

/* The element a native's argument is a node of (NULL for another value). */
static struct dom_element *
prelude_element_of(
	vm_value value)
{
	struct dom_node *node;

	node = bind_node_of(value);
	if (node == NULL || node->type != DOM_ELEMENT)
		return NULL;
	return (struct dom_element *)node;
}

/*
 * timelineMeasure(source, subject, axis, inset0, inset1, layout): what a
 * script's scroll or view timeline measures: null when it is inactive,
 * undefined when only a layout could tell, or [scroll, E0, E1, X0, X1,
 * horizontal, scroller (null: the document's), direction, scroll length].
 */
static int
prelude_timeline_measure(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_timeline_query query;
	struct bind_timeline_measure measure;
	struct bind_window *window;
	struct wb_units insets[2];
	vm_value parts[9];
	vm_value value;
	size_t mark;
	unsigned slot;
	int known;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->detached || window->host.script_timeline == NULL)
		return 0;

	/* What is asked, the inset texts copied before anything is laid out. */
	memset(&query, 0, sizeof(query));
	query.source = prelude_element_of(js_argument(args, count, 0));
	query.subject = prelude_element_of(js_argument(args, count, 1));
	value = js_argument(args, count, 2);
	if (vm_value_is_number(value))
		query.axis = (int)vm_value_as_number(value);
	query.layout = vm_to_boolean(js_argument(args, count, 5));
	status = 0;
	for (slot = 0; slot < 2U; slot++) {
		wb_units_init(&insets[slot]);
		value = js_argument(args, count, 3U + slot);
		if (status == 0 && vm_value_is_string(value))
			status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), &insets[slot]);
		query.inset[slot] = insets[slot].data;
		query.inset_length[slot] = insets[slot].length;
	}
	known = 0;
	if (status == 0)
		known = window->host.script_timeline(window->host.context, window, &query, &measure);
	wb_units_release(&insets[0]);
	wb_units_release(&insets[1]);
	if (status != 0)
		return status;
	if (known < 0)
		*result = VM_VALUE_UNDEFINED;
	if (known <= 0)
		return 0;

	/* The measure as an array. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 9U; slot++)
		parts[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 9U);
	parts[0] = vm_value_number(measure.scroll);
	for (slot = 0; slot < 4U; slot++)
		parts[1U + slot] = vm_value_number(measure.edge[slot]);
	parts[5] = vm_value_boolean(measure.horizontal);
	parts[6] = VM_VALUE_NULL;
	if (measure.scroller != NULL)
		status = bind_wrap(window, &measure.scroller->node, &parts[6]);
	parts[7] = vm_value_int32(measure.direction);
	parts[8] = vm_value_number(measure.scroll_length);
	if (status == 0)
		status = js_builtin_array(realm, parts, 9U, result);
	return vm_pin_return(realm->heap, mark, status);
}

/* timelineScroll(scroller, horizontal): how far an element (null: the document) is scrolled along an axis, in CSS pixels. */
static int
prelude_timeline_scroll(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *scroller;
	struct bind_window *window;
	int horizontal;
	double x;
	double y;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	scroller = prelude_element_of(js_argument(args, count, 0));
	horizontal = vm_to_boolean(js_argument(args, count, 1));
	x = 0.0;
	y = 0.0;
	if (scroller != NULL) {
		x = scroller->scroll_x;
		y = scroller->scroll_y;
	} else {
		bind_window_scroll(window, &x, &y);
	}
	*result = vm_value_number(horizontal ? x : y);
	return 0;
}

/* timelineSource(subject): the element a view timeline of the subject scrolls in, or with no subject document.scrollingElement; or null. */
static int
prelude_timeline_source(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->detached || window->host.script_timeline_source == NULL)
		return 0;
	element = window->host.script_timeline_source(window->host.context, window, prelude_element_of(js_argument(args, count, 0)));
	if (element == NULL)
		return 0;
	return bind_wrap(window, &element->node, result);
}

/* timelinesEnabled(): whether scroll driven animations are on. */
static int
prelude_timelines_enabled(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = vm_value_boolean(css_timelines_enabled());
	return 0;
}

/* timelineLive(set): the objects a WeakSet of the prelude's holds now, in an array (the set itself holds them weakly). */
static int
prelude_timeline_live(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value set;
	vm_value key;
	vm_value value;
	vm_value *live;
	uint32_t index;
	size_t held;
	size_t filled;
	size_t mark;
	int status;
	int found;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	set = js_argument(args, count, 0);
	if (!vm_value_is_object(set))
		return 0;

	/* Counted, then taken: nothing between the two walks allocates on the heap. */
	held = 0U;
	index = 0U;
	for (;;) {
		found = js_collection_step(set, &index, &key, &value);
		if (!found)
			break;
		held++;
	}
	live = calloc(held + 1U, sizeof(*live));
	if (live == NULL)
		return ENOMEM;
	index = 0U;
	for (filled = 0U; filled < held; filled++) {
		found = js_collection_step(set, &index, &key, &value);
		if (!found)
			break;
		live[filled] = key;
	}

	/* The array holds them; the pins do until it does. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local_values(realm->heap, live, filled);
	status = js_builtin_array(realm, live, (uint32_t)filled, result);
	status = vm_pin_return(realm->heap, mark, status);
	free(live);
	return status;
}

/* setTimelineHook(function): the function bind_timeline_sample calls (phase, serial), which returns whether it marked something. */
static int
prelude_set_timeline_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setTimelineHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->timeline_hook = vm_value_as_cell(hook);
	return 0;
}

/* timelineCount(change): adds to the timelines scripts hold that the window's frames sample. */
static int
prelude_timeline_count(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value value;
	int change;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	value = js_argument(args, count, 0);
	if (!vm_value_is_number(value))
		return 0;
	change = (int)vm_value_as_number(value);
	if (change < 0 && (unsigned)-change > window->script_timelines)
		change = -(int)window->script_timelines;
	window->script_timelines += (unsigned)change;
	window->timelines += (unsigned)change;
	return 0;
}

/* timelineInsetValid(text): whether a string is one inset of a view timeline. */
static int
prelude_timeline_inset_valid(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	vm_value value;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(0);
	value = js_argument(args, count, 0);
	if (!vm_value_is_string(value))
		return 0;
	wb_units_init(&units);
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), &units);
	if (status == 0)
		status = css_timeline_inset_valid(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (status == EINVAL)
		return 0;
	if (status != 0)
		return status;
	*result = vm_value_boolean(1);
	return 0;
}

/*
 * timelineLength(subject, source, text, basis, layout): the pixels an offset
 * of animation-range stands for in the style of the subject (of the source
 * without one), its percentage of basis pixels; null when there is no box or
 * the text is not an offset, undefined when only a layout could tell.
 */
static int
prelude_timeline_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_timeline_query query;
	struct bind_timeline_measure measure;
	struct bind_window *window;
	struct wb_units units;
	vm_value value;
	int known;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	value = js_argument(args, count, 2);
	if (window->detached || window->host.script_timeline == NULL || !vm_value_is_string(value))
		return 0;

	/* What is asked, the text copied before anything is laid out. */
	memset(&query, 0, sizeof(query));
	query.subject = prelude_element_of(js_argument(args, count, 0));
	query.source = prelude_element_of(js_argument(args, count, 1));
	query.layout = vm_to_boolean(js_argument(args, count, 4));
	wb_units_init(&units);
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), &units);
	query.length_text = units.data;
	query.length_text_length = units.length;
	value = js_argument(args, count, 3);
	if (vm_value_is_number(value))
		query.length_basis = vm_value_as_number(value);
	known = 0;
	if (status == 0)
		known = window->host.script_timeline(window->host.context, window, &query, &measure);
	wb_units_release(&units);
	if (status != 0)
		return status;
	if (known < 0)
		*result = VM_VALUE_UNDEFINED;
	else if (known > 0)
		*result = vm_value_number(measure.length);
	return 0;
}

/*
 * parseRange(text): an edge of animation-range a script wrote, as [the range
 * name's number, where its offset starts, where it ends] in the text (the last
 * two 0 without an offset), or null for another text.
 */
static int
prelude_timeline_range_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	vm_value parts[3];
	vm_value value;
	size_t from;
	size_t to;
	int name;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	value = js_argument(args, count, 0);
	if (!vm_value_is_string(value))
		return 0;
	wb_units_init(&units);
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), &units);
	if (status == 0)
		status = css_timeline_range_text(realm->heap, units.data, units.length, &name, &from, &to);
	wb_units_release(&units);
	if (status == EINVAL)
		return 0;
	if (status != 0)
		return status;
	parts[0] = vm_value_int32(name);
	parts[1] = vm_value_number((double)from);
	parts[2] = vm_value_number((double)to);
	return js_builtin_array(realm, parts, 3U, result);
}

/* timelineUnit(unit, number): a CSSUnitValue, as CSS.percent and CSS.px make them. */
static int
prelude_timeline_unit(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value arguments[2];
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);
	mark = vm_pin_enter(realm->heap);
	arguments[0] = js_argument(args, count, 0);
	arguments[1] = js_argument(args, count, 1);
	vm_pin_local_values(realm->heap, arguments, 2U);
	status = bind_surface_group_call(realm, "CSSUnitValue", "factory", arguments, 2U, result);
	return vm_pin_return(realm->heap, mark, status);
}

/* timelineTime(): the time of the document's timeline (milliseconds of the window's clock), which stands still between frames. */
static int
prelude_timeline_time(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	if (!window->detached && window->host.animation_time != NULL)
		*result = vm_value_number(window->host.animation_time(window->host.context));
	else
		*result = vm_value_number(bind_window_current_time(window));
	return 0;
}

/* Fills what a media query of the window is tested against. */
void
bind_window_media_env(
	const struct bind_window *window,
	struct css_media_env *env)
{
	memset(env, 0, sizeof(*env));
	env->width = (float)window->viewport_exact_width;
	env->height = (float)window->viewport_exact_height;
	env->viewport_width = env->width;
	env->viewport_height = env->height;
	env->dark = window->dark;
	env->fullscreen = window->window_fullscreen;
	env->resolution = (float)window->device_scale;
	env->device_width = (float)window->screen_width;
	env->device_height = (float)window->screen_height;
	env->scripting = (window->sandbox & BIND_SANDBOX_SCRIPTS) == 0;
	env->em = CSS_MEDIA_EM_PIXELS;
	env->rem = CSS_MEDIA_EM_PIXELS;
	env->lh = 0.0f;
	env->rlh = 0.0f;
	env->measure = NULL;
	env->measure_context = NULL;
}

/*
 * Tells whether a media query list written as text holds at the window's
 * viewport, resolution, screen and color scheme (what matchMedia reports);
 * *matches is 1 when it does.  Returns 0, or an error.
 */
int
bind_window_media_matches(
	struct bind_window *window,
	const struct vm_string *text,
	int *matches)
{
	struct wb_units units;
	struct css_media_env env;
	size_t index;
	int status;

	/* A frame's viewport is its element's content box now. */
	*matches = 0;
	status = bind_frame_viewport(window);
	if (status != 0)
		return status;

	/* The text as UTF-16 units. */
	wb_units_init(&units);
	for (index = 0; index < text->length; index++) {
		status = wb_units_append_code_point(&units, vm_string_at(text, index));
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* The list tested at the viewport, the resolution and the screen. */
	bind_window_media_env(window, &env);
	env.measure = window_media_measure;
	env.measure_context = window;
	status = css_media_text_matches(units.data, units.length, &env, matches);
	wb_units_release(&units);
	return status;
}

/* One font unit of a media query of a window, as its host measures it by the initial font (the em and rem forms are alike); negative without one. */
static float
window_media_measure(
	void *context,
	int measure,
	int root)
{
	const struct bind_window *window;

	UNUSED_PARAMETER(root);
	window = context;
	if (window->host.media_font_unit == NULL)
		return -1.0f;

	/* Succeeded: the host's answer. */
	return window->host.media_font_unit(window->host.context, measure);
}

/*
 * mediaMatches(text): whether a media query list holds at the window's
 * viewport and color scheme (what matchMedia reports).
 */
static int
prelude_media_matches(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value argument;
	int matches;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The text to test. */
	window = bind_window_of(realm);
	argument = js_argument(args, count, 0);
	if (!vm_value_is_string(argument))
		return vm_throw_type_error(realm, "mediaMatches: parameter 1 is not a string.");

	/* The list tested at the viewport, the resolution and the screen. */
	status = bind_window_media_matches(window, (struct vm_string *)vm_value_as_cell(argument), &matches);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	*result = vm_value_boolean(matches);
	return 0;
}

/*
 * mediaQueries(text): the media queries of a list written as text, each as
 * CSSOM serializes it, in an array (none for an empty list).
 */
static int
prelude_media_queries(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_string *text;
	struct wb_units units;
	struct wb_units written;
	struct wb_vector ends;
	vm_value argument;
	size_t index;
	int is_string;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The text to write. */
	argument = js_argument(args, count, 0);
	is_string = vm_value_is_string(argument);
	if (!is_string)
		return vm_throw_type_error(realm, "mediaQueries: parameter 1 is not a string.");
	text = (const struct vm_string *)vm_value_as_cell(argument);

	/* The text as UTF-16 units. */
	wb_units_init(&units);
	wb_units_init(&written);
	wb_vector_init(&ends, sizeof(size_t));
	status = 0;
	for (index = 0; status == 0 && index < text->length; index++)
		status = wb_units_append_code_point(&units, vm_string_at(text, index));

	/* The list written again, and its queries as an array of strings. */
	if (status == 0)
		status = css_media_text_canonical(units.data, units.length, &written, &ends);
	if (status == 0)
		status = prelude_media_query_array(realm, &written, &ends, result);
	wb_vector_release(&ends);
	wb_units_release(&written);
	wb_units_release(&units);
	return status;
}

/* Makes the array of the queries that end at ends in written, which ", " separates. */
static int
prelude_media_query_array(
	struct vm_realm *realm,
	const struct wb_units *written,
	const struct wb_vector *ends,
	vm_value *result)
{
	vm_value array;
	struct vm_string *string;
	struct vm_cell *root;
	const size_t *end;
	size_t start;
	size_t index;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);

	/* The array is held while the strings are made. */
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	root = vm_value_as_cell(array);

	/* One string for each query. */
	start = 0;
	for (index = 0; index < ends->count; index++) {
		end = wb_vector_at(ends, index);
		string = vm_string_from_units(realm->heap, written->data + start, *end - start);
		if (string == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)index), vm_value_cell(&string->cell), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
		start = *end + 2U;
	}
	*result = vm_value_cell(&vm_object_now(vm_object_of(array))->cell);

cleanup:
	vm_heap_remove_root(realm->heap, &root);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * containerQueries(text): an @container prelude's queries, each as its name
 * and its condition (either may be empty) one after the other in an array;
 * null for a prelude that drops its rule.
 */
static int
prelude_container_queries(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_string *text;
	struct wb_units units;
	struct wb_units written;
	struct wb_vector ends;
	vm_value argument;
	size_t index;
	int is_string;
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The prelude. */
	argument = js_argument(args, count, 0);
	is_string = vm_value_is_string(argument);
	if (!is_string)
		return vm_throw_type_error(realm, "containerQueries: parameter 1 is not a string.");
	text = (const struct vm_string *)vm_value_as_cell(argument);

	/* The text as UTF-16 units. */
	wb_units_init(&units);
	wb_units_init(&written);
	wb_vector_init(&ends, sizeof(size_t));
	status = 0;
	for (index = 0; status == 0 && index < text->length; index++)
		status = wb_units_append_code_point(&units, vm_string_at(text, index));

	/* The queries written again, their parts as an array of strings. */
	valid = 0;
	if (status == 0)
		status = css_container_text_canonical(units.data, units.length, &written, &ends, &valid);
	*result = VM_VALUE_NULL;
	if (status == 0 && valid)
		status = prelude_media_query_array(realm, &written, &ends, result);
	wb_vector_release(&ends);
	wb_units_release(&written);
	wb_units_release(&units);
	return status;
}

/* setMediaQueryHook(function): the function the window calls when its viewport or color scheme changed. */
static int
prelude_set_media_query_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setMediaQueryHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->media_query_hook = vm_value_as_cell(hook);
	return 0;
}

/* setCookieHook(function): the function the window calls when cookies it watches have changed. */
static int
prelude_set_cookie_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setCookieHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->cookie_hook = vm_value_as_cell(hook);
	return 0;
}

/* setSvgStringHook(function): the function that gives an SVG element's href as an SVGAnimatedString. */
static int
prelude_set_svg_string_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setSvgStringHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->svg_string_hook = vm_value_as_cell(hook);
	return 0;
}

/* cookieWatch(on): starts or stops watching the cookies for this window; watching begins after the changes there are now. */
static int
prelude_cookie_watch(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int on;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);

	/* Stopping. */
	on = js_argument(args, count, 0) == VM_VALUE_TRUE;
	if (!on) {
		bind_cookie_watch_end(window);
		return 0;
	}

	/* Starting: a window that is gone, or whose host watches nothing, does not. */
	if (window->cookie_watched || window->detached || window->host.cookie_watch == NULL || window->host.cookie_changed == NULL)
		return 0;
	window->cookie_seen = window->host.cookie_changed(window->host.context);
	status = window->host.cookie_watch(window->host.context, window, 1);
	if (status != 0)
		return status;

	/* Succeeded: the window watches. */
	window->cookie_watched = 1;
	return 0;
}

/* setViewportHook(function): the function the window calls when the viewport's real size changed (visualViewport's resize). */
static int
prelude_set_viewport_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setViewportHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->viewport_hook = vm_value_as_cell(hook);
	return 0;
}

/* setFullscreenHook(function): the prelude's function of the fullscreen elements (the states, the events, the document left). */
static int
prelude_set_fullscreen_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;
	int callable;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Only a function can be called later. */
	hook = js_argument(args, count, 0);
	callable = vm_value_is_callable(hook);
	if (!callable)
		return vm_throw_type_error(realm, "setFullscreenHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->fullscreen_hook = vm_value_as_cell(hook);

	/* Succeeded: the hook is kept. */
	return 0;
}

/* Tells whether a window's document may be fullscreen: its permissions policy gives it, in a program that can make its window so. */
static int
prelude_fullscreen_able(
	struct bind_window *window)
{
	int permitted;
	int able;

	/* A retired document may not. */
	if (window->detached)
		return 0;

	/* The permissions policy. */
	permitted = bind_window_permitted(window, BIND_PERMISSION_FULLSCREEN);
	if (!permitted)
		return 0;

	/* The program. */
	if (window->host.program_fullscreen == NULL)
		return 0;
	able = window->host.program_fullscreen(window->host.context);
	if (!able)
		return 0;

	/* Succeeded: it may be. */
	return 1;
}

/* fullscreenEnabled(): whether this window's document may be fullscreen (its permissions policy gives it, in a program that can make its window so). */
static int
prelude_fullscreen_enabled(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int able;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Neither a retired document nor one whose program has no full screen. */
	able = prelude_fullscreen_able(bind_window_of(realm));
	*result = vm_value_boolean(able);

	/* Succeeded: the answer is given. */
	return 0;
}

/* askFullscreen(enter): asks the program to make its window fullscreen (true) or to leave it, which the view takes. */
static int
prelude_ask_fullscreen(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *root;
	vm_value enter;
	int refused;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->detached)
		return 0;
	enter = js_argument(args, count, 0);

	/* The outermost window of the agent asks: 1 to enter, 2 to leave; a later one replaces one not taken. */
	if (window->frame == NULL) {
		window->fullscreen_request = 2;
		if (enter == VM_VALUE_TRUE)
			window->fullscreen_request = 1;
		else
			window->fullscreen_leaver = NULL;
		return 0;
	}

	/* A frame's goes through it. */
	root = prelude_fullscreen_root(window);
	if (root == window)
		return 0;
	if (enter != VM_VALUE_TRUE) {
		window->fullscreen_asking = 0;
		(void)prelude_fullscreen_frame_ask(root, window->frame, 0);
		return 0;
	}
	window->fullscreen_asking = 1;
	refused = prelude_fullscreen_frame_ask(root, window->frame, 1);
	if (refused)
		bind_window_set_fullscreen(window, BROWSER_FULLSCREEN_REFUSED);

	/* Succeeded: the request is on its way, or answered. */
	return 0;
}

/* fullscreenLeaveFrame(element): an iframe of this document is fullscreen no longer, so the document it shows is not either. */
static int
prelude_fullscreen_leave_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Only an element shows a document. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	prelude_fullscreen_tell_frame(bind_window_of(realm), (struct dom_element *)node, BROWSER_FULLSCREEN_NONE);

	/* Succeeded: the frame is told. */
	return 0;
}

/* setFullscreen(element, on): makes the element fullscreen or takes it out of it (the page is styled again). */
static int
prelude_set_fullscreen(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	vm_value wanted;
	int on;
	int order;
	int root;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Only an element can be. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	wanted = js_argument(args, count, 1);
	on = 0;
	if (wanted == VM_VALUE_TRUE)
		on = 1;

	/* A fullscreen element's removal from the document is watched for. */
	if (on) {
		error = prelude_fullscreen_watch(bind_window_of(realm), element);
		if (error != 0)
			return error;
	} else {
		prelude_fullscreen_unwatch(bind_window_of(realm), element);
	}

	/*
	 * Any but the document element takes a place in the top layer, above what was opened before; the document element
	 * fills the viewport already and keeps its own place.
	 */
	root = 0;
	if (node->parent != NULL && node->parent->type == DOM_DOCUMENT)
		root = 1;
	order = 0;
	if (on && !root)
		order = prelude_top_layer_next();
	element->popover_open = order;
	if (order != 0)
		element->top_place = order;
	element->dialog_modal = 0;
	element->fullscreen = on;
	if (order != 0)
		node->document->modal_opened = 1;
	dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
	prelude_fullscreen_ancestor(bind_window_of(realm));
	if (order != 0)
		prelude_top_layer_reveal(node);

	/* Succeeded: the element is as asked. */
	return 0;
}

/* Watches the window's document for the removal of an element made fullscreen.  Returns 0, or an errno value. */
static int
prelude_fullscreen_watch(
	struct bind_window *window,
	struct dom_element *element)
{
	struct vm_cell *cell;
	struct vm_cell **held;
	size_t index;
	int error;

	/* Kept already. */
	cell = &element->node.cell;
	for (index = 0; index < window->fullscreen_elements.count; index++) {
		held = wb_vector_at(&window->fullscreen_elements, index);
		if (*held == cell)
			return 0;
	}

	/* The document's removals are told from the first one on. */
	if (window->fullscreen_removal == NULL) {
		error = dom_removal_subscribe(window->document, window, prelude_fullscreen_removed, &window->fullscreen_removal);
		if (error != 0)
			return error;
	}

	/* Succeeded: the element is kept. */
	return wb_vector_push(&window->fullscreen_elements, &cell);
}

/* Watches an element no more: it is fullscreen no longer. */
static void
prelude_fullscreen_unwatch(
	struct bind_window *window,
	const struct dom_element *element)
{
	struct vm_cell **held;
	struct vm_cell **last;
	size_t index;

	/* The last takes its place. */
	for (index = 0; index < window->fullscreen_elements.count; index++) {
		held = wb_vector_at(&window->fullscreen_elements, index);
		if (*held != &element->node.cell)
			continue;
		last = wb_vector_at(&window->fullscreen_elements, window->fullscreen_elements.count - 1U);
		*held = *last;
		wb_vector_pop(&window->fullscreen_elements);
		return;
	}
}

/*
 * A node is about to leave the document: a fullscreen element in it (it, or
 * one below it, through shadow trees too) is watched no longer, and the
 * script hears of it at the next rendering update (the DOM takes its state
 * as it goes out).  Nothing runs here.
 */
static void
prelude_fullscreen_removed(
	void *context,
	struct dom_node *removed)
{
	struct bind_window *window;
	struct dom_element *element;
	struct vm_cell **held;
	struct vm_cell **last;
	size_t index;
	int inside;

	/* A node that only moves keeps its full screen. */
	if (removed->document->moving)
		return;

	/* Each fullscreen element the node takes out. */
	window = context;
	index = 0;
	while (index < window->fullscreen_elements.count) {
		held = wb_vector_at(&window->fullscreen_elements, index);
		element = (struct dom_element *)(void *)*held;
		inside = removed == &element->node || dom_shadow_including_ancestor(removed, &element->node);
		if (!inside) {
			index++;
			continue;
		}

		/* It leaves full screen. */
		window->fullscreen_removed = 1;
		last = wb_vector_at(&window->fullscreen_elements, window->fullscreen_elements.count - 1U);
		*held = *last;
		wb_vector_pop(&window->fullscreen_elements);
	}
}

/*
 * Marks the document element while the window holds a fullscreen element
 * below it, whose root does not scroll then (the user agent's sheet), and
 * takes the mark away otherwise; the document element fullscreen itself keeps
 * its own state.
 */
static void
prelude_fullscreen_ancestor(
	struct bind_window *window)
{
	struct dom_node *child;
	struct dom_element *root;
	struct vm_cell **held;
	size_t index;
	int mark;

	/* The document element. */
	for (child = window->document->node.first_child; child != NULL && child->type != DOM_ELEMENT; child = child->next)
		;
	if (child == NULL)
		return;
	root = (struct dom_element *)child;
	if (root->fullscreen == 1)
		return;

	/* Whether an element below it is fullscreen. */
	mark = 0;
	for (index = 0; index < window->fullscreen_elements.count; index++) {
		held = wb_vector_at(&window->fullscreen_elements, index);
		if (*held != &root->node.cell)
			mark = 2;
	}

	/* The page is styled again when the mark changes. */
	if (root->fullscreen == mark)
		return;
	root->fullscreen = mark;
	dom_note_change(&root->node, DOM_CHANGE_STATE, NULL, NULL);
}

/* fullscreenNote(): fullscreen events wait for the next rendering update. */
static int
prelude_fullscreen_note(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	window->fullscreen_events = 1;

	/* Succeeded: the next update fires them. */
	return 0;
}

/* The outermost window of the agent that the window is nested in (itself, when it is none's frame or its ancestors are gone). */
static struct bind_window *
prelude_fullscreen_root(
	struct bind_window *window)
{
	struct bind_window *parent;
	int depth;

	/* Out through the documents that hold the iframes. */
	for (depth = 0; depth < 64 && window->frame != NULL; depth++) {
		parent = window->frame->node.document->view;
		if (parent == NULL || parent->detached)
			break;
		window = parent;
	}

	/* Succeeded: the window the program is asked through. */
	return window;
}

/*
 * A frame's document (the iframe element of this agent that shows it) asks
 * the outermost window of the agent to enter full screen or to leave it.
 * Returns 1 when an enter is refused, since another frame's waits for its
 * answer.
 */
static int
prelude_fullscreen_frame_ask(
	struct bind_window *root,
	struct dom_element *element,
	int enter)
{
	if (!enter) {
		root->fullscreen_leaver = &element->node.cell;
		root->fullscreen_request = 2;
		return 0;
	}

	/* One at a time: the others are refused. */
	if (root->fullscreen_asker != NULL && root->fullscreen_asker != &element->node.cell)
		return 1;
	root->fullscreen_asker = &element->node.cell;

	/* A window the page holds already grants at once; one asked already answers both. */
	if (root->fullscreen_state == BROWSER_FULLSCREEN_PAGE && !root->fullscreen_asking)
		bind_window_set_fullscreen(root, BROWSER_FULLSCREEN_PAGE);
	else if (!root->fullscreen_asking)
		root->fullscreen_request = 1;

	/* Succeeded: the answer comes. */
	return 0;
}

/* Whether a media element's full screen button shows (bind.h). */
int
bind_fullscreen_button_able(
	const struct dom_element *element)
{
	struct bind_window *window;
	int able;

	/* A document with no window has no script to ask. */
	window = element->node.document->view;
	if (window == NULL || window->fullscreen_hook == NULL)
		return 0;

	/* As document.fullscreenEnabled. */
	able = prelude_fullscreen_able(window);
	if (!able)
		return 0;

	/* Succeeded: the button shows. */
	return 1;
}

/* A press of a media element's full screen button (bind.h). */
void
bind_fullscreen_button_press(
	struct dom_element *element)
{
	struct bind_window *window;
	vm_value held;
	size_t mark;
	int empty;
	int status;

	/* A document with no window, or a retired one, is not fullscreen. */
	window = element->node.document->view;
	if (window == NULL || window->detached)
		return;

	/* The element is held while the script runs; a failure is reported to the page by the call. */
	mark = vm_pin_enter(window->realm->heap);
	held = vm_value_cell(&element->node.cell);
	vm_pin_argument(window->realm->heap, &held);
	status = prelude_fullscreen_element_call(window, 7, element, &empty);
	(void)vm_pin_return(window->realm->heap, mark, status);
}

/* A frame of another agent's request (bind.h). */
int
bind_window_fullscreen_frame(
	struct dom_element *element,
	unsigned permissions,
	int enter)
{
	struct bind_window *window;
	struct bind_window *root;

	/* An iframe of no window is refused. */
	window = element->node.document->view;
	if (window == NULL || window->detached)
		return 1;

	/* An enter needs the feature in the frame's document and in this one. */
	if (enter && ((permissions & BIND_PERMISSION_FULLSCREEN) == 0U || !bind_window_permitted(window, BIND_PERMISSION_FULLSCREEN)))
		return 1;
	root = prelude_fullscreen_root(window);
	return prelude_fullscreen_frame_ask(root, element, enter);
}

/* Tells whether the window's request that waits is one of its frames' (bind.h). */
int
bind_window_fullscreen_relayed(
	const struct bind_window *window)
{
	if (window == NULL || window->fullscreen_asker == NULL)
		return 0;

	/* Succeeded: it serves a frame. */
	return 1;
}

/* A retired frame's window gives up the full screen it held or asked for (internal.h). */
void
bind_window_fullscreen_gone(
	struct bind_window *window)
{
	struct bind_window *root;
	struct bind_window *walk;
	int depth;
	int held;

	/* Only a frame that had a part in one, while the documents around it stay. */
	if (window->frame == NULL)
		return;
	held = window->fullscreen_state == BROWSER_FULLSCREEN_PAGE || window->fullscreen_asking;
	if (!held)
		return;
	walk = window;
	for (depth = 0; depth < 64 && walk->frame != NULL; depth++) {
		walk = walk->frame->node.document->view;
		if (walk == NULL || walk->detached)
			return;
	}
	root = walk;

	/* A request that waits is dropped with no error; one that was granted is left. */
	if (root->fullscreen_asker == &window->frame->node.cell)
		root->fullscreen_asker = NULL;
	if (window->fullscreen_state == BROWSER_FULLSCREEN_PAGE)
		(void)prelude_fullscreen_frame_ask(root, window->frame, 0);
}

/* Calls the hook with an op and an iframe element of the window's document; *empty tells that the window holds no element after it. */
static int
prelude_fullscreen_element_call(
	struct bind_window *window,
	int op,
	struct dom_element *element,
	int *empty)
{
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	int status;

	/* A window whose prelude set no hook holds no element. */
	*empty = 1;
	if (window->fullscreen_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);
	vm_pin_local(window->realm->heap, &arguments[2]);
	arguments[2] = VM_VALUE_UNDEFINED;
	status = bind_wrap(window, &element->node, &arguments[2]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The call, whose failure is the page's to report. */
	arguments[0] = vm_value_int32(op);
	arguments[1] = vm_value_int32(0);
	status = vm_call(window->realm, vm_value_cell(window->fullscreen_hook), VM_VALUE_UNDEFINED, arguments, 3U, &returned);
	status = bind_callback_status(window, status, "a fullscreen listener");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	*empty = returned == VM_VALUE_TRUE;
	status = bind_checkpoint(window);

	/* Succeeded: the hook has run. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * The program granted the full screen a frame's document asked for: each
 * document from the outermost down to the asker's parent makes the iframe on
 * the way fullscreen, and the asker is told.
 */
static int
prelude_fullscreen_chain_enter(
	struct bind_window *root,
	struct dom_element *asker)
{
	struct dom_element *chain[64];
	struct bind_window *window;
	struct bind_window *child;
	vm_value held[64];
	size_t count;
	size_t index;
	size_t mark;
	int remote;
	int empty;
	int status;

	/* The iframes from the asker's out, all of them still in documents of this agent. */
	count = 0;
	for (;;) {
		window = asker->node.document->view;
		if (window == NULL || window->detached || count == 64U)
			return 0;
		chain[count++] = asker;
		if (window == root)
			break;
		asker = window->frame;
		if (asker == NULL)
			return 0;
	}

	/* A document that left meanwhile asks no more. */
	child = bind_frame_child(&chain[0]->node);
	remote = chain[0]->frame_remote != NULL;
	if (!remote && (child == NULL || child->detached || !child->fullscreen_asking))
		return 0;

	/* The elements are held while the scripts run. */
	mark = vm_pin_enter(root->realm->heap);
	for (index = 0; index < count; index++) {
		held[index] = vm_value_cell(&chain[index]->node.cell);
		vm_pin_argument(root->realm->heap, &held[index]);
	}

	/* The outermost first. */
	status = 0;
	for (index = count; index > 0U && status == 0; index--) {
		window = chain[index - 1U]->node.document->view;
		if (window == NULL || window->detached)
			continue;
		window->fullscreen_state = BROWSER_FULLSCREEN_PAGE;
		status = prelude_fullscreen_element_call(window, 4, chain[index - 1U], &empty);
	}
	window = chain[0]->node.document->view;
	if (status == 0 && window != NULL)
		prelude_fullscreen_tell_frame(window, chain[0], BROWSER_FULLSCREEN_PAGE);

	/* Succeeded: the documents hold it. */
	return vm_pin_return(root->realm->heap, mark, status);
}

/*
 * A frame's document left full screen.  Where each document from its parent
 * out holds only the iframes on the way, the window leaves and they hear of
 * it from that; else the documents up to the one that holds an element of its
 * own put the iframes away now.  Returns 1 when the window has to leave full
 * screen, else 0.
 */
static int
prelude_fullscreen_chain_leave(
	struct bind_window *root,
	struct dom_element *leaver)
{
	int alone;

	/* Asked first of each document, nothing changed. */
	alone = prelude_fullscreen_chain_walk(root, leaver, 6);
	if (alone)
		return 1;

	/* Put away up to the document that keeps an element. */
	(void)prelude_fullscreen_chain_walk(root, leaver, 5);
	return 0;
}

/*
 * Calls the hook with the op from the leaver's iframe out, document by
 * document, while each says that no element is left (1: all did, out to the
 * outermost window).
 */
static int
prelude_fullscreen_chain_walk(
	struct bind_window *root,
	struct dom_element *leaver,
	int op)
{
	struct bind_window *window;
	struct dom_element *element;
	vm_value held;
	size_t mark;
	int depth;
	int empty;
	int status;

	element = leaver;
	for (depth = 0; depth < 64 && element != NULL; depth++) {
		window = element->node.document->view;
		if (window == NULL || window->detached)
			break;
		mark = vm_pin_enter(window->realm->heap);
		held = vm_value_cell(&element->node.cell);
		vm_pin_argument(window->realm->heap, &held);
		status = prelude_fullscreen_element_call(window, op, element, &empty);
		(void)vm_pin_return(window->realm->heap, mark, status);
		if (status != 0 || !empty)
			return 0;
		if (op == 5)
			window->fullscreen_state = BROWSER_FULLSCREEN_NONE;
		if (window == root)
			break;
		element = window->frame;
	}

	/* Succeeded: every document said so. */
	return 1;
}

/* Tells the document an iframe of the window's shows a state of the full screen. */
static void
prelude_fullscreen_tell_frame(
	struct bind_window *window,
	struct dom_element *element,
	int state)
{
	struct bind_window *child;

	/* One of this agent. */
	child = bind_frame_child(&element->node);
	if (child != NULL) {
		if (!child->detached)
			bind_window_set_fullscreen(child, state);
		return;
	}

	/* One of another, which the embedder reaches. */
	if (element->frame_remote != NULL && window->host.remote != NULL && window->host.remote->fullscreen != NULL)
		window->host.remote->fullscreen(window->host.remote_context, element, state);
}

/* The window left the page's full screen: so do the documents in its frames that held it. */
static void
prelude_fullscreen_tell_tree(
	struct bind_window *window,
	int state)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;

	if (window->document == NULL || window->context_depth >= 64U)
		return;
	for (walk = dom_embedder_first(&cursor, window->document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child != NULL) {
			if (!child->detached && child->fullscreen_state != BROWSER_FULLSCREEN_NONE)
				bind_window_set_fullscreen(child, state);
			else if (!child->detached)
				prelude_fullscreen_tell_tree(child, state);
		} else if (walk->frame_remote != NULL) {
			prelude_fullscreen_tell_frame(window, walk, state);
		}
	}
}

/* Calls the prelude's fullscreen hook with an op and a state, then runs the jobs it left. */
static int
prelude_fullscreen_call(
	struct vm_cover cover,
	struct bind_window *window,
	int op,
	int state)
{
	vm_value arguments[2];
	vm_value callee;
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &callee);
	vm_pin_local(window->realm->heap, &returned);

	/* The call, whose failure is the page's to report. */
	callee = vm_value_cell(window->fullscreen_hook);
	arguments[0] = vm_value_int32(op);
	arguments[1] = vm_value_int32(state);
	status = vm_function_call_covered(cover, window->realm, &callee, &vm_undefined_slot, arguments, 2U, &returned);
	status = bind_callback_status(window, status, "a fullscreen listener");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The promises it settled run their reactions. */
	status = bind_checkpoint_covered(cover, window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the hook has run. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* setCloseHook(function): the prelude's function of close requests and light dismiss. */
static int
prelude_set_close_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;
	int callable;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Only a function can be called later. */
	hook = js_argument(args, count, 0);
	callable = vm_value_is_callable(hook);
	if (!callable)
		return vm_throw_type_error(realm, "setCloseHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->close_hook = vm_value_as_cell(hook);

	/* Succeeded: the hook is kept. */
	return 0;
}

/* setCloseNeeds(bits): what the prelude has now to close (BIND_CLOSE_*). */
static int
prelude_set_close_needs(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value needs;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The prelude passes a small integer. */
	needs = js_argument(args, count, 0);
	window = bind_window_of(realm);
	window->close_needs = 0U;
	if (vm_value_is_int32(needs))
		window->close_needs = (unsigned)vm_value_as_int32(needs);

	/* Succeeded: the engine asks for what is said. */
	return 0;
}

/* isConstructor(value): whether new applies to the value (Array.fromAsync picks its result by it). */
static int
prelude_is_constructor(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value value;
	int constructs;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The answer is the engine's own test. */
	value = js_argument(args, count, 0);
	constructs = vm_value_is_constructor(value);
	*result = VM_VALUE_FALSE;
	if (constructs)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is a boolean. */
	return 0;
}

/* activationStamp(): a number that changes at each of the user's activations of the window (0 before the first). */
static int
prelude_activation_stamp(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The time of the last one in microseconds, which a double holds exactly. */
	window = bind_window_of(realm);
	*result = vm_value_number((double)(window->activation_ns / 1000U));

	/* Succeeded: the stamp is given. */
	return 0;
}

/*
 * Calls the prelude's close hook with an op, a node (NULL: none) and a place,
 * then runs the jobs it left.  *answer is what it returned.
 */
static int
prelude_close_call(
	struct bind_window *window,
	int op,
	struct dom_node *target,
	double client_x,
	double client_y,
	vm_value *answer)
{
	struct vm_heap *heap;
	struct vm_cell *root;
	vm_value arguments[4];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* The window is freed with a managed realm, which a listener can cut off. */
	heap = window->realm->heap;
	root = NULL;
	if (window->realm->managed)
		root = &window->realm->cell;
	status = vm_heap_add_root(heap, &root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(heap, arguments, 4U);
	vm_pin_local(heap, &returned);

	/* The arguments. */
	arguments[0] = vm_value_int32(op);
	arguments[2] = vm_value_number(client_x);
	arguments[3] = vm_value_number(client_y);
	if (target != NULL)
		status = bind_wrap(window, target, &arguments[1]);

	/* The call, whose failure is the page's to report. */
	if (status == 0) {
		status = vm_call(window->realm, vm_value_cell(window->close_hook), VM_VALUE_UNDEFINED, arguments, 4U, &returned);
		status = bind_callback_status(window, status, "a close listener");
	}

	/* The promises it settled run their reactions. */
	if (status == 0) {
		*answer = returned;
		status = bind_checkpoint(window);
	}

	/* Gives the slots and the root back. */
	vm_pin_leave(heap, mark);
	vm_heap_remove_root(heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the hook has run. */
	return 0;
}

/* The number of the next element of the top layer: a later one is above (counted for the process with an atomic). */
static int
prelude_top_layer_next(void)
{
	static int top_layer_order;
	int order;

	order = portable_atomic_add_fetch(&top_layer_order, 1, PORTABLE_RELAXED);

	/* Succeeded: the number is the caller's. */
	return order;
}

/* Has the content that an element of the top layer is in shown, where content-visibility auto skips it. */
static void
prelude_top_layer_reveal(
	struct dom_node *node)
{
	struct bind_window *window;

	/* The window the element's document is in, which has the layout. */
	window = node->document->view;
	if (window != NULL && window->host.scroll_reveal != NULL)
		window->host.scroll_reveal(window->host.context, node);
}

/* viewportExact(): the viewport's width and height in CSS pixels as real numbers, in a new array. */
static int
prelude_viewport_exact(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value sizes[2];
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A frame's viewport is its element's content box now. */
	window = bind_window_of(realm);
	status = bind_frame_viewport(window);
	if (status != 0)
		return status;

	/* The two sizes. */
	sizes[0] = vm_value_number(window->viewport_exact_width);
	sizes[1] = vm_value_number(window->viewport_exact_height);
	return js_builtin_array(realm, sizes, 2, result);
}

/*
 * Tells what the window's close watchers, popovers and dialogs have to
 * close (BIND_CLOSE_*), so that a key or a press asks only then.
 */
unsigned
bind_close_needs(
	const struct bind_window *window)
{
	/* A window that is gone, or whose prelude set no hook, has nothing. */
	if (window->detached || window->close_hook == NULL)
		return 0U;

	/* A dialog shown by its open attribute alone is one the prelude learns of when it is asked. */
	if ((window->close_needs & BIND_CLOSE_PRESS) == 0U && prelude_dialog_open(window))
		return window->close_needs | BIND_CLOSE_REQUEST | BIND_CLOSE_PRESS;

	/* Succeeded: what the prelude said it has. */
	return window->close_needs;
}

/* Tells whether the window's document has a dialog with both an open and a closedby attribute (asked once a press or an Escape). */
static int
prelude_dialog_open(
	const struct bind_window *window)
{
	const struct dom_element *element;
	const struct dom_node *root;
	const struct dom_node *node;

	/* Every element, in tree order. */
	root = &window->document->node;
	node = root->first_child;
	while (node != NULL) {
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_DIALOG)) {
			element = (const struct dom_element *)node;
			if (dom_attribute_ascii(element, "open") != NULL && dom_attribute_ascii(element, "closedby") != NULL)
				return 1;
		}

		/* The next one: a child, else the next sibling of the nearest ancestor that has one. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}

	/* None. */
	return 0;
}

/*
 * Asks the window to close what a close request (Escape) closes.  *handled
 * says whether there was something, even when a listener kept it.
 */
int
bind_close_request(
	struct bind_window *window,
	int *handled)
{
	vm_value answer;
	unsigned needs;
	int error;

	/* Nothing to close leaves the key to the view. */
	*handled = 0;
	needs = bind_close_needs(window);
	if ((needs & BIND_CLOSE_REQUEST) == 0U)
		return 0;

	/* The prelude closes the last group of its watchers. */
	answer = VM_VALUE_UNDEFINED;
	error = prelude_close_call(window, 0, NULL, 0.0, 0.0, &answer);
	if (error != 0)
		return error;
	if (answer == VM_VALUE_TRUE)
		*handled = 1;

	/* Succeeded: the request is answered. */
	return 0;
}

/*
 * Tells the window of a press (released 0) or a release on a node at a place
 * of its viewport: what a press and a release outside close (a popover, a
 * dialog closedby any) is closed.
 */
int
bind_light_dismiss(
	struct bind_window *window,
	struct dom_node *target,
	int released,
	double client_x,
	double client_y)
{
	vm_value answer;
	unsigned needs;
	int op;
	int error;

	/* A page with nothing to close pays no more than this. */
	needs = bind_close_needs(window);
	if ((needs & BIND_CLOSE_PRESS) == 0U)
		return 0;

	/* The prelude decides what the press or the release closes. */
	op = 1;
	if (released)
		op = 2;
	answer = VM_VALUE_UNDEFINED;
	error = prelude_close_call(window, op, target, client_x, client_y, &answer);
	if (error != 0)
		return error;

	/* Succeeded: the press is told. */
	return 0;
}

/*
 * Tells whether the steps of a rendering update that follow a change of
 * the viewport are waiting: a resize event not yet fired, or media query
 * lists to ask again.
 */
int
bind_viewport_steps_pending(
	const struct bind_window *window)
{
	/* A window that is gone has none. */
	if (window->detached)
		return 0;

	/* A state of the window's full screen the hook has not had, or fullscreen events not fired. */
	if (window->fullscreen_hook != NULL && (window->fullscreen_told_count != 0U || window->fullscreen_events || window->fullscreen_removed))
		return 1;

	/* A window with no size yet has no others. */
	if (!window->viewport_reported)
		return 0;

	/* The size differs from the one a resize event reported. */
	if (window->viewport_width != window->reported_width || window->viewport_height != window->reported_height)
		return 1;

	/* The real size differs from the one visualViewport's resize last reported. */
	if (window->viewport_hook != NULL &&
	    (window->viewport_exact_width != window->reported_exact_width || window->viewport_exact_height != window->reported_exact_height))
		return 1;

	/* The media query lists, when the prelude has the hook to ask them. */
	if (window->media_changed && window->media_query_hook != NULL)
		return 1;
	return 0;
}

/*
 * Runs the steps of a rendering update that follow a change of the
 * viewport: the window's full screen states (a request's promise settles
 * before the resize it brought), the window's resize event, visualViewport's
 * resize event, then the media query lists whose result changed fire their
 * change events (in the order they were made), then the fullscreen events.
 * The caller, which gives its cover, has the window in a root.
 */
int
bind_viewport_steps(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct dom_element *asker;
	vm_value callee;
	vm_value returned;
	int canceled;
	int status;
	size_t mark;
	int state;

	/* Nothing waits. */
	if (!bind_viewport_steps_pending(window))
		return 0;

	/* The fullscreen elements taken out of the document since: the script drops them, and the window goes out with the last. */
	if (window->fullscreen_removed && window->fullscreen_hook != NULL) {
		window->fullscreen_removed = 0;
		prelude_fullscreen_ancestor(window);
		status = prelude_fullscreen_call(cover, window, 3, 0);
		if (status != 0)
			return status;
	}

	/* The window's full screen states the program told, oldest first. */
	while (window->fullscreen_told_count != 0U && window->fullscreen_hook != NULL) {
		state = window->fullscreen_told[0];
		window->fullscreen_told_count--;
		memmove(window->fullscreen_told, window->fullscreen_told + 1, window->fullscreen_told_count * sizeof(window->fullscreen_told[0]));

		/* The answer to a frame's request reaches its documents before the outermost one hears of it. */
		if ((state == BROWSER_FULLSCREEN_PAGE || state == BROWSER_FULLSCREEN_REFUSED) && window->fullscreen_asker != NULL) {
			asker = (struct dom_element *)(void *)window->fullscreen_asker;
			window->fullscreen_asker = NULL;
			if (state == BROWSER_FULLSCREEN_PAGE) {
				status = prelude_fullscreen_chain_enter(window, asker);
				if (status != 0)
					return status;
			} else if (asker->node.document->view != NULL) {
				prelude_fullscreen_tell_frame(asker->node.document->view, asker, BROWSER_FULLSCREEN_REFUSED);
			}
		}
		status = prelude_fullscreen_call(cover, window, 0, state);
		if (status != 0)
			return status;
	}

	/* The resize event, when the size is not the one last reported. */
	if (window->viewport_width != window->reported_width || window->viewport_height != window->reported_height) {
		window->reported_width = window->viewport_width;
		window->reported_height = window->viewport_height;
		status = bind_fire_event_covered(cover, window, NULL, "resize", 0, &canceled);
		if (status != 0)
			return status;
		status = bind_checkpoint_covered(cover, window);
		if (status != 0)
			return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &callee);
	vm_pin_local(window->realm->heap, &returned);

	/* visualViewport's resize, after the window's. */
	if (window->viewport_hook != NULL &&
	    (window->viewport_exact_width != window->reported_exact_width || window->viewport_exact_height != window->reported_exact_height)) {
		window->reported_exact_width = window->viewport_exact_width;
		window->reported_exact_height = window->viewport_exact_height;
		callee = vm_value_cell(window->viewport_hook);
		status = vm_function_call_covered(cover, window->realm, &callee, &vm_undefined_slot, NULL, 0U, &returned);
		status = bind_callback_status(window, status, "a visualViewport listener");
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		status = bind_checkpoint_covered(cover, window);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The media query lists, after the resize. */
	if (window->media_changed && window->media_query_hook != NULL) {
		window->media_changed = 0;
		callee = vm_value_cell(window->media_query_hook);
		status = vm_function_call_covered(cover, window->realm, &callee, &vm_undefined_slot, NULL, 0U, &returned);
		status = bind_callback_status(window, status, "a media query listener");
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		status = bind_checkpoint_covered(cover, window);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The fullscreen events noted, after the resize. */
	if (window->fullscreen_events && window->fullscreen_hook != NULL) {
		window->fullscreen_events = 0;
		status = prelude_fullscreen_call(cover, window, 1, 0);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Succeeded: the steps are done. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Whether cookies the window watches have changed since it last read them. */
int
bind_cookie_steps_pending(
	const struct bind_window *window)
{
	uint64_t changed;

	/* A window that is gone, or that watches nothing, has none. */
	if (window->detached || !window->cookie_watched || window->cookie_hook == NULL || window->host.cookie_changed == NULL)
		return 0;

	/* A number it has not read. */
	changed = window->host.cookie_changed(window->host.context);
	return changed != window->cookie_seen;
}

/*
 * Fires cookieStore's change events for the changes of the cookies the
 * window watches, on the window's own turn (the jar only wakes the page).
 */
int
bind_cookie_steps(
	struct bind_window *window)
{
	vm_value returned;
	uint64_t changed;
	size_t mark;
	int pending;
	int status;

	/* Nothing waits. */
	pending = bind_cookie_steps_pending(window);
	if (!pending)
		return 0;
	changed = window->host.cookie_changed(window->host.context);

	/* The hook reads the changes and fires the events. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);
	status = vm_call(window->realm, vm_value_cell(window->cookie_hook), VM_VALUE_UNDEFINED, NULL, 0, &returned);
	status = bind_callback_status(window, status, "a cookie change listener");

	/* A hook that read none leaves none waiting. */
	if (window->cookie_seen < changed)
		window->cookie_seen = changed;
	if (status == 0)
		status = bind_checkpoint(window);

	/* Succeeded or not: the pins end. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Ends the window's watch of the cookies, when it has one. */
void
bind_cookie_watch_end(
	struct bind_window *window)
{
	/* Nothing is watched. */
	if (!window->cookie_watched)
		return;

	/* The host counts one window less; a failure to stop leaves nothing to do. */
	window->cookie_watched = 0;
	if (window->host.cookie_watch != NULL)
		(void)window->host.cookie_watch(window->host.context, window, 0);
}

/*
 * Takes what a top-level window's script asked of the program's full
 * screen: whether it asked, with *enter 1 to go fullscreen and 0 to leave it.
 */
int
bind_take_fullscreen(
	struct bind_window *window,
	int *enter)
{
	struct dom_element *leaver;
	struct bind_window *child_window;

	/* Nothing asked. */
	if (window == NULL || window->fullscreen_request == 0)
		return 0;

	/* A frame's leave goes out through the documents around it first; the window stays while one of them holds it. */
	if (window->fullscreen_request == 2 && window->fullscreen_leaver != NULL) {
		leaver = (struct dom_element *)(void *)window->fullscreen_leaver;
		window->fullscreen_leaver = NULL;
		window->fullscreen_request = 0;
		if (!prelude_fullscreen_chain_leave(window, leaver)) {
			child_window = leaver->node.document->view;
			if (child_window != NULL && !child_window->detached)
				prelude_fullscreen_tell_frame(child_window, leaver, BROWSER_FULLSCREEN_NONE);
			return 0;
		}
		*enter = 0;
		return 1;
	}

	/* The request, handed over; an enter waits for its answer from here on. */
	*enter = 0;
	if (window->fullscreen_request == 1) {
		*enter = 1;
		window->fullscreen_asking = 1;
	}
	window->fullscreen_request = 0;
	return 1;
}

/* Tells whether a request of the script for the program's full screen waits for the view. */
int
bind_window_fullscreen_pending(
	const struct bind_window *window)
{
	/* No window has none. */
	if (window == NULL || window->fullscreen_request == 0)
		return 0;

	/* Succeeded: one waits. */
	return 1;
}

/*
 * Gives a window the state of the program's full screen (an enum
 * browser_fullscreen), which its script takes at the next rendering update.
 * PAGE and REFUSED answer a request; a refusal changes nothing else.
 */
void
bind_window_set_fullscreen(
	struct bind_window *window,
	int state)
{
	unsigned last;

	/* No window hears nothing. */
	if (window == NULL || window->detached)
		return;

	/* The answer to an enter, and the state the window is in. */
	if (state == BROWSER_FULLSCREEN_PAGE || state == BROWSER_FULLSCREEN_REFUSED)
		window->fullscreen_asking = 0;
	if (state != BROWSER_FULLSCREEN_REFUSED)
		window->fullscreen_state = state;

	/* Kept for the hook after the ones before it; a full list has its last replaced. */
	last = window->fullscreen_told_count;
	if (last == BIND_FULLSCREEN_TOLD)
		last = BIND_FULLSCREEN_TOLD - 1;
	window->fullscreen_told[last] = state;
	window->fullscreen_told_count = last + 1U;

	/* A window the page no longer holds takes its frames out too. */
	if (state == BROWSER_FULLSCREEN_NONE || state == BROWSER_FULLSCREEN_WINDOW)
		prelude_fullscreen_tell_tree(window, state);
}

/*
 * Puts away the full screen of a window whose document is left: its script
 * drops its fullscreen elements and requests with no event.  Returns whether
 * the window held the program's full screen for its page or had asked for it.
 */
int
bind_window_fullscreen_left(
	struct bind_window *window)
{
	int held;
	int stopped;

	/* No window holds nothing. */
	if (window == NULL || window->detached)
		return 0;

	/* What it held or asked for. */
	held = 0;
	if (window->fullscreen_state == BROWSER_FULLSCREEN_PAGE || window->fullscreen_asking || window->fullscreen_request == 1)
		held = 1;
	if (!held)
		return 0;

	/* Nothing of it is taken or told afterwards. */
	window->fullscreen_asker = NULL;
	window->fullscreen_leaver = NULL;
	window->fullscreen_request = 0;
	window->fullscreen_asking = 0;
	window->fullscreen_state = BROWSER_FULLSCREEN_NONE;
	window->fullscreen_told_count = 0U;
	window->fullscreen_events = 0;
	window->fullscreen_removed = 0;

	/* The script drops its elements (one whose script was stopped runs no more, and its failures are its own). */
	stopped = bind_window_was_terminated(window);
	if (!stopped && window->fullscreen_hook != NULL)
		(void)prelude_fullscreen_call(VM_COVER_NONE, window, 2, 0);

	/* Succeeded: the program's full screen was held for the document. */
	return 1;
}

/*
 * Tells the prelude about the animations of the elements after a layout: op 0 starts a round, 1 names an element that has an
 * animation (its name, and its delay, duration and iteration count in milliseconds and times), 2 ends the round (the elements not named stop),
 * 6 starts the animations the round named anew (after the layout's transitions, whose events come first),
 * 3 says that a transition runs (the prelude asks for frames, and notes the elements' changes at each of them, until none does), 5 that
 * only animations that turn run (the prelude asks for a frame at each of their steps, as animationTick says), and 4 names
 * an element as 1 does after it went out of the document and came back (an animation it ran is cancelled, and it starts anew).  8 added
 * to 1 or 4 says that the element's animation is paused (its time, and so its events, stand still until it runs again).  16 or 32 added
 * to 1 or 4 (the pseudo-element shifted by 4) say the animation is of the element's ::before or ::after.  serial is the one of the
 * animation named (the one its Animation object has), 0 for the other ops and for none.
 */
int
bind_animation_sync(
	struct bind_window *window,
	int op,
	struct dom_element *element,
	const struct vm_string *name,
	double delay,
	double duration,
	double iterations,
	uint32_t serial)
{
	struct vm_realm *realm;
	vm_value arguments[7];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 7U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 7U);
	vm_pin_local(window->realm->heap, &returned);

	realm = window->realm;
	if (window->animation_hook == NULL || window->detached)
		return vm_pin_return(window->realm->heap, mark, 0);
	arguments[0] = vm_value_int32(op);
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = VM_VALUE_UNDEFINED;
	if (element != NULL) {
		status = bind_wrap(window, &element->node, &arguments[1]);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}
	if (name != NULL)
		arguments[2] = vm_value_cell((struct vm_cell *)name);
	arguments[3] = vm_value_number(delay);
	arguments[4] = vm_value_number(duration);
	arguments[5] = vm_value_number(iterations);
	arguments[6] = vm_value_number((double)serial);
	status = vm_call(realm, vm_value_cell(window->animation_hook), VM_VALUE_UNDEFINED, arguments, 7, &returned);
	status = bind_callback_status(window, status, "an animation event");

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Calls the prelude's sample of the scroll and view timelines scripts hold:
 * phase 0 before a frame's callbacks, 1 after a layout, serial the number of
 * the layout measured (0: measure every time).  Returns 1 when it wants one
 * more layout.
 */
int
bind_timeline_sample(
	struct bind_window *window,
	int phase,
	uint32_t serial)
{
	struct vm_realm *realm;
	vm_value arguments[2];
	vm_value returned;
	size_t mark;
	int status;
	int marked;

	if (window->timeline_hook == NULL || window->detached || window->realm == NULL)
		return 0;

	/* The hook's answer is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &returned);
	arguments[0] = vm_value_int32(phase);
	arguments[1] = vm_value_number((double)serial);
	status = vm_call(realm, vm_value_cell(window->timeline_hook), VM_VALUE_UNDEFINED, arguments, 2, &returned);
	status = bind_callback_status(window, status, "a scroll timeline sample");
	marked = status == 0 && vm_to_boolean(returned);
	(void)vm_pin_return(realm->heap, mark, 0);
	return marked;
}

/* Whether the transition events are on (the prelude has its function, and the window is not gone). */
int
bind_transition_enabled(
	const struct bind_window *window)
{
	return window->transition_hook != NULL && !window->detached;
}

/* Begins a pass of the layouts the transition events follow; gives its number (a property is reported again on the next one). */
uint32_t
bind_transition_begin(
	struct bind_window *window)
{
	window->transition_pass++;
	return window->transition_pass;
}

/*
 * Tells the prelude a property of an element that has a transition changed its value since the pass before: its name and number, the
 * transition's delay and duration in milliseconds, and the serial of the transition the motions run for it (0 when they run none).  The
 * number of one of the element's ::before or ::after has the pseudo-element above DOM_TRANSITION_PSEUDO_SHIFT.
 */
int
bind_transition_start(
	struct bind_window *window,
	struct dom_element *element,
	const char *name,
	int property,
	double delay,
	double duration,
	uint32_t serial)
{
	struct vm_realm *realm;
	vm_value arguments[7];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 7U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 7U);
	vm_pin_local(window->realm->heap, &returned);

	realm = window->realm;
	if (!bind_transition_enabled(window))
		return vm_pin_return(window->realm->heap, mark, 0);
	arguments[0] = vm_value_int32(1);
	status = bind_wrap(window, &element->node, &arguments[1]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = bind_string(realm, name, &arguments[2]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[3] = vm_value_int32(property);
	arguments[4] = vm_value_number(delay);
	arguments[5] = vm_value_number(duration);
	arguments[6] = vm_value_number((double)serial);
	status = vm_call(realm, vm_value_cell(window->transition_hook), VM_VALUE_UNDEFINED, arguments, 7, &returned);
	status = bind_callback_status(window, status, "a transition event");

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Ends a pass: the prelude drops the running transitions of the properties the pass did not report (it is not called when none run). */
int
bind_transition_end(
	struct bind_window *window)
{
	struct vm_realm *realm;
	vm_value arguments[6];
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	realm = window->realm;
	if (!bind_transition_enabled(window) || !window->transition_live)
		return vm_pin_return(window->realm->heap, mark, 0);
	arguments[0] = vm_value_int32(2);
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = VM_VALUE_UNDEFINED;
	arguments[3] = VM_VALUE_UNDEFINED;
	arguments[4] = VM_VALUE_UNDEFINED;
	arguments[5] = VM_VALUE_UNDEFINED;
	status = vm_call(realm, vm_value_cell(window->transition_hook), VM_VALUE_UNDEFINED, arguments, 6, &returned);
	status = bind_callback_status(window, status, "a transition event");

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/* setTransitionLive(on): whether the prelude has transitions running (the pass ends call it only then). */
static int
prelude_set_transition_live(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	bind_window_of(realm)->transition_live = vm_to_boolean(js_argument(args, count, 0)) ? 1 : 0;
	return 0;
}

/*
 * animationTick(): notes the change of the elements with a running transition (the frame that follows computes their styles again);
 * true when any still runs, else the milliseconds until the next step of the animations that only turn, else false (when the ones
 * that turn are all out of sight too, until a scroll, bind_note_scroll, or a layout asks for their steps again).
 */
static int
prelude_animation_tick(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int running;
	int rest;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	rest = 0;
	running = bind_window_animation_tick(window, &rest);
	window->turns_unseen = running == 0 && rest < 0;
	*result = running == 0 && rest > 0 ? vm_value_int32(rest) : vm_value_boolean(running != 0);
	return 0;
}

/*
 * transitionSeen(element, property): whether the pass now reported the property (a number) of the element, and the element had the
 * record before the pass (a record the pass made means the element came back to the document, and what ran before it is gone).
 */
static int
prelude_transition_seen(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_element *element;
	size_t index;
	double number;
	int property;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	if (!vm_value_is_object(js_argument(args, count, 0)) || bind_this_node(realm, js_argument(args, count, 0), &node) != 0)
		return 0;
	window = bind_window_of(realm);
	if (node->type != DOM_ELEMENT || node->document != window->document)
		return 0;
	element = (struct dom_element *)node;
	status = vm_to_number(realm, js_argument(args, count, 1), &number);
	if (status != 0)
		return status;
	property = (int)number;
	for (index = 0; index < element->transition_count; index++) {
		if (element->transitions[index].property == property && element->transitions[index].pass == window->transition_pass &&
		    element->transitions[index].born != window->transition_pass) {
			*result = VM_VALUE_TRUE;
			break;
		}
	}
	return 0;
}

/* frameHold(on): a document in a frame holds its painting (the page keeps showing the last one) or lets it go. */
static int
prelude_frame_hold(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double on;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_number(realm, js_argument(args, count, 0), &on);
	if (status != 0)
		return status;
	if (window->frame != NULL) {
		struct bind_window *parent;

		/* The painting of the frame as it is now is the one that stays. */
		parent = window->frame->node.document->view;
		if (on != 0.0 && !window->frame_hold && parent != NULL && !parent->detached && parent->host.frame_capture != NULL)
			parent->host.frame_capture(parent->host.context, window->frame);
		window->frame_hold = on != 0.0;
	}
	return 0;
}

/* renderingHold(on): the window's animation frames, and what an update of its rendering does before them, wait from now on, or go on. */
static int
prelude_rendering_hold(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double on;
	int status;

	/* Whether they wait. */
	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_number(realm, js_argument(args, count, 0), &on);
	if (status != 0)
		return status;

	/* Succeeded: noted. */
	window->frames_suppressed = on != 0.0;
	return 0;
}

/* renderingEnd(f): calls a function once at the end of the window's next rendering update, which is asked for (one that waits already is forgotten). */
static int
prelude_rendering_end(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value function;
	int callable;
	int status;

	/* The function. */
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	function = js_argument(args, count, 0);
	callable = vm_value_is_callable(function);
	if (!callable)
		return vm_throw_type_error(realm, "renderingEnd: parameter 1 is not a function.");

	/* The update it waits for. */
	window = bind_window_of(realm);
	window->rendering_end = vm_value_as_cell(function);
	status = bind_rendering_request(window);
	if (status != 0)
		return status;

	/* Succeeded: it waits. */
	return 0;
}

/* viewTransitionActive(on, types): tells the page whether a view transition is active and the strings of its types. */
static int
prelude_view_transition_active(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *types[8];
	vm_value list;
	struct vm_string *string;
	vm_value item;
	vm_value length_value;
	double length;
	double on;
	size_t used;
	size_t index;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &length_value);
	vm_pin_local(realm->heap, &list);

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_number(realm, js_argument(args, count, 0), &on);
	if (status != 0)
		return status;
	used = 0;
	if (vm_value_is_object(js_argument(args, count, 1))) {
		list = vm_value_cell(vm_object_of(js_argument(args, count, 1)));
		status = vm_get(realm, list, vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &length_value);
		if (status != 0)
			return status;
		status = vm_to_number(realm, length_value, &length);
		if (status != 0)
			return status;
		for (index = 0; index < (size_t)length && used < 8U; index++) {
			status = vm_get(realm, list, vm_value_int32((int32_t)index), &item);
			if (status != 0)
				return status;
			status = vm_to_string(realm, item, &string);
			if (status != 0)
				return status;
			string = vm_atom(realm->heap, string);
			if (string != NULL)
				types[used++] = string;
		}
	}
	if (window->host.view_transition_active != NULL)
		window->host.view_transition_active(window->host.context, on != 0.0, types, used);
	return 0;
}

/*
 * importModule(specifier, json, referrer): a promise of the namespace of the module the specifier names, for import().  The
 * specifier is resolved against the referrer (the base URL of the script or module the import() is in) or, when that is
 * undefined, the document's base URL.  Whether the module is let in as the script's own is decided here, from the source
 * of the page's script that is running (what the loader's caller could say is not asked).  A failure is thrown.
 */
static int
prelude_import_module(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_script_source *script;
	struct bind_window *window;
	struct wb_buffer specifier;
	struct wb_buffer base;
	unsigned source_flags;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->host.import_module == NULL)
		return vm_throw_error(realm, VM_ERROR_TYPE, "Failed to fetch dynamically imported module");

	/* The specifier. */
	wb_buffer_init(&specifier);
	wb_buffer_init(&base);
	status = prelude_utf8_argument(args, count, 0, &specifier, &present);
	if (status != 0 || !present) {
		wb_buffer_release(&specifier);
		return status;
	}

	/* The base: the referrer, else the document's. */
	status = prelude_utf8_argument(args, count, 2, &base, &present);
	if (status == 0 && !present)
		status = prelude_document_base_text(window->document, &base);
	if (status != 0) {
		wb_buffer_release(&specifier);
		wb_buffer_release(&base);
		return status;
	}

	/* The flags of the source of the page's script that called import(). */
	script = vm_script_source_of(vm_incumbent_source(realm->heap));
	source_flags = script != NULL ? script->flags : 0U;
	status = window->host.import_module(window->host.context, window, wb_buffer_string(&specifier), wb_buffer_string(&base),
	    js_argument(args, count, 1) == vm_value_boolean(1), source_flags, result);
	wb_buffer_release(&specifier);
	wb_buffer_release(&base);
	return status;
}

/* setImportLoader(function): the function every import() of the realm calls; only the first one set is kept, and no script can read it back. */
static int
prelude_set_import_loader(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value loader;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	loader = js_argument(args, count, 0);
	if (realm->import_loader == VM_VALUE_UNDEFINED && vm_value_is_callable(loader))
		realm->import_loader = loader;
	return 0;
}

/* animationOff(flag): a computed style is read without the value an @keyframes animation gives its filters and grid tracks. */
static int
prelude_animation_off(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double flag;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 1U)
		return 0;
	status = vm_to_number(realm, args[0], &flag);
	if (status != 0)
		return status;
	css_animation_off(flag != 0.0);
	return 0;
}

/* numberExact(flag): the numbers of the computed values read next are written with all of their digits, not six. */
static int
prelude_number_exact(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double flag;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 1U)
		return 0;
	status = vm_to_number(realm, args[0], &flag);
	if (status != 0)
		return status;
	bind_computed_exact(flag != 0.0);
	return 0;
}

/* animationHeld(declaration, name): whether an !important declaration of a computed declaration's element sets the property its animations leave. */
static int
prelude_animation_held(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	char name[64];
	uint32_t index;
	uint16_t unit;
	int held;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;
	if (count < 2U)
		return 0;

	/* The property's name, in ASCII. */
	status = vm_to_string(realm, args[1], &string);
	if (status != 0)
		return status;
	if (string->length >= sizeof(name))
		return 0;
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit == 0 || unit > 0x7fU)
			return 0;
		name[index] = (char)unit;
	}
	name[index] = '\0';

	/* Succeeded: whether it is held. */
	status = bind_computed_held(realm, args[0], name, &held);
	if (status != 0)
		return status;
	if (held)
		*result = VM_VALUE_TRUE;
	return 0;
}

/* animationElapsed(declaration, index): the seconds a computed declaration's element's animation (the index of its name) has run by the page's clock; -1 when it has no clock. */
static int
prelude_animation_elapsed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double index;
	double elapsed;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_number(-1.0);
	if (count < 2U)
		return 0;
	status = vm_to_number(realm, args[1], &index);
	if (status != 0)
		return status;
	if (!(index >= 0.0 && index < (double)CSS_ANIMATIONS))
		return 0;
	if (bind_computed_animation_elapsed(realm, args[0], (int)index, &elapsed))
		*result = vm_value_number(elapsed);
	return 0;
}

/* animationRoot(declaration): the shadow root whose style rule wrote a computed declaration's animation-name; null for the document's. */
static int
prelude_animation_root(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	if (count < 1U)
		return 0;
	return bind_computed_animation_root(realm, args[0], result);
}

/* Converts a pseudo-element enum value to its CSS selector string, or NULL for the element itself. */
static const char *
prelude_pseudo_name(
	int pseudo)
{
	size_t index;

	/* Looks up the selector string in the shared motion pseudo-element table. */
	for (index = 0; index < sizeof(prelude_pseudo_entries) / sizeof(prelude_pseudo_entries[0]); index++) {
		if (prelude_pseudo_entries[index].pseudo == pseudo)
			return prelude_pseudo_entries[index].name;
	}

	/* No motion pseudo-element selector corresponds to this value. */
	return NULL;
}

/* Converts a pseudo-element CSS selector string to its enum value, or CSS_PSEUDO_ELEMENT_NONE. */
static int
prelude_pseudo_from_string(
	const struct vm_string *string)
{
	size_t index;
	int matched;

	/* Matches string against the shared motion pseudo-element table. */
	for (index = 0; index < sizeof(prelude_pseudo_entries) / sizeof(prelude_pseudo_entries[0]); index++) {
		matched = vm_string_equal_ascii(string, prelude_pseudo_entries[index].name);
		if (matched)
			return prelude_pseudo_entries[index].pseudo;
	}

	/* Unrecognized selector maps to the element itself. */
	return CSS_PSEUDO_ELEMENT_NONE;
}

/*
 * cssAnimations(root, subtree): brings style and layout up to date and returns a flat array of
 * [element, pseudo, kind, name, serial, currentTimeMs, startTimeMs, playState, pending, index, delayMs, durationMs, timing]
 * for each relevant CSS transition (kind 1) or CSS animation (kind 0) under root in composite order.
 */
static int
prelude_css_animations(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *root;
	struct wb_vector listed;
	struct css_motion_listed *items;
	vm_value array;
	struct vm_cell *roots[2];
	struct vm_string *string;
	vm_value value;
	const char *pseudo_text;
	int subtree;
	size_t index;
	int32_t out_index;
	int play_state;
	int kind;
	vm_value pseudo_value;
	int status;

	UNUSED_PARAMETER(this_value);
	root = bind_node_of(js_argument(args, count, 0));
	subtree = count >= 2U ? vm_to_boolean(args[1]) : 1;
	window = bind_window_of(realm);
	if (root != NULL && root->document != NULL && root->document->view != NULL)
		window = root->document->view;

	/* Prepares the output array and GC root slots. */
	wb_vector_init(&listed, sizeof(struct css_motion_listed));
	roots[0] = NULL;
	roots[1] = NULL;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &pseudo_value);

	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[0] = vm_value_as_cell(array);
	if (window == NULL || window->host.css_animations == NULL || window->detached) {
		*result = array;
		goto cleanup;
	}

	/* Collects listed CSS transitions and animations from the page. */
	status = window->host.css_animations(window->host.context, root, &listed);
	if (status != 0)
		goto cleanup;
	items = listed.items;
	out_index = 0;
	for (index = 0; index < listed.count; index++) {
		if (!subtree && root != NULL && root->type == DOM_ELEMENT) {
			if (items[index].element != (const struct dom_element *)root || items[index].pseudo != CSS_PSEUDO_ELEMENT_NONE)
				continue;
		}

		/* A view transition's pseudo-element is named by its transition: one of none is not listed. */
		kind = CSS_PSEUDO_KIND(items[index].pseudo);
		pseudo_value = VM_VALUE_EMPTY;
		if (kind >= CSS_PSEUDO_ELEMENT_VT_ROOT && kind <= CSS_PSEUDO_ELEMENT_VT_NEW) {
			status = prelude_transition_pseudo_string(realm, window, items[index].element, items[index].pseudo, &pseudo_value);
			if (status != 0)
				goto cleanup;
			if (pseudo_value == VM_VALUE_EMPTY)
				continue;
		}

		/* 0: element */
		status = bind_wrap(window, (struct dom_node *)&items[index].element->node, &value);
		if (status != 0)
			goto cleanup;
		roots[1] = vm_value_is_cell(value) ? vm_value_as_cell(value) : NULL;
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), value, VM_PROPERTY_DEFAULT);
		roots[1] = NULL;
		if (status != 0)
			goto cleanup;

		/* 1: pseudo */
		pseudo_text = prelude_pseudo_name(items[index].pseudo);
		if (pseudo_value != VM_VALUE_EMPTY) {
			value = pseudo_value;
		} else if (pseudo_text != NULL) {
			string = vm_string_from_utf8(realm->heap, pseudo_text, strlen(pseudo_text));
			if (string == NULL) {
				status = ENOMEM;
				goto cleanup;
			}
			value = vm_value_cell(&string->cell);
		} else {
			value = VM_VALUE_NULL;
		}
		roots[1] = vm_value_is_cell(value) ? vm_value_as_cell(value) : NULL;
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), value, VM_PROPERTY_DEFAULT);
		roots[1] = NULL;
		if (status != 0)
			goto cleanup;

		/* 2: kind (1 transition, 0 animation) */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), vm_value_int32(items[index].transition ? 1 : 0), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 3: name (property name or animation-name) */
		if (items[index].transition && items[index].property != NULL) {
			string = vm_string_from_utf8(realm->heap, items[index].property, strlen(items[index].property));
			if (string == NULL) {
				status = ENOMEM;
				goto cleanup;
			}
			value = vm_value_cell(&string->cell);
		} else if (items[index].name != NULL) {
			string = vm_string_from_units(realm->heap, items[index].name, items[index].name_length);
			if (string == NULL) {
				status = ENOMEM;
				goto cleanup;
			}
			value = vm_value_cell(&string->cell);
		} else {
			value = VM_VALUE_NULL;
		}
		roots[1] = vm_value_is_cell(value) ? vm_value_as_cell(value) : NULL;
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), value, VM_PROPERTY_DEFAULT);
		roots[1] = NULL;
		if (status != 0)
			goto cleanup;

		/* 4: serial */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), vm_value_number((double)items[index].serial), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 5: currentTimeMs */
		value = !items[index].transition && !items[index].resolved ? VM_VALUE_NULL : vm_value_number(items[index].elapsed * 1000.0);
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), value, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 6: startTimeMs (null while paused or pending) */
		value = items[index].paused || items[index].pending || (!items[index].transition && !items[index].resolved) ? VM_VALUE_NULL : vm_value_number(items[index].start * 1000.0);
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), value, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 7: playState (0 running, 1 paused, 2 finished) */
		play_state = items[index].paused ? 1 : (items[index].finished ? 2 : 0);
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), vm_value_int32(play_state), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 8: pending */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), items[index].pending ? VM_VALUE_TRUE : VM_VALUE_FALSE, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 9: index */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), vm_value_int32(items[index].index), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 10: delayMs */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), vm_value_number(items[index].delay * 1000.0), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 11: durationMs */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), vm_value_number(items[index].duration * 1000.0), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* 12: timing (for transitions, else null) */
		if (items[index].timing != NULL && items[index].timing[0] != '\0') {
			string = vm_string_from_utf8(realm->heap, items[index].timing, strlen(items[index].timing));
			if (string == NULL) {
				status = ENOMEM;
				goto cleanup;
			}
			value = vm_value_cell(&string->cell);
		} else {
			value = VM_VALUE_NULL;
		}
		roots[1] = vm_value_is_cell(value) ? vm_value_as_cell(value) : NULL;
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), value, VM_PROPERTY_DEFAULT);
		roots[1] = NULL;
		if (status != 0)
			goto cleanup;

		/* 13: the progress timeline's number (0: the document's timeline) */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(out_index++), vm_value_number((double)items[index].timeline), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
	}
	*result = vm_value_cell(&vm_object_now(vm_object_of(array))->cell);

cleanup:
	wb_vector_release(&listed);
	vm_heap_remove_root(realm->heap, &roots[1]);
	vm_heap_remove_root(realm->heap, &roots[0]);
	return status;
}

/*
 * cssAnimationControl(target, serial, operation, timeMs): controls a CSS animation or transition by serial, in the
 * document target is in now (the animation of an element moved to another document is found there, not here).
 * operation 0 returns current elapsed time in ms (or null if gone);
 * operations 1..5 (pause, play, set currentTime, finish, cancel) return 0 on success, -1 if not found, -2 if invalid state.
 */
static int
prelude_css_animation_control(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *target;
	uint32_t serial;
	int32_t operation;
	double time_ms;
	double elapsed;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(-1);
	if (count < 3U)
		return 0;
	status = vm_to_uint32(realm, args[1], &serial);
	if (status != 0)
		return status;
	status = vm_to_int32(realm, args[2], &operation);
	if (status != 0)
		return status;
	time_ms = 0.0;
	if (count >= 4U) {
		status = vm_to_number(realm, args[3], &time_ms);
		if (status != 0)
			return status;
	}

	/* The animation is found in the document of its target, else in the caller's. */
	target = bind_node_of(args[0]);
	window = bind_window_of(realm);
	if (target != NULL &&
	    target->document != NULL &&
	    target->document->view != NULL)
		window = target->document->view;
	if (window == NULL || window->host.css_animation_control == NULL || window->detached) {
		if (operation == 0)
			*result = VM_VALUE_NULL;
		return 0;
	}
	elapsed = 0.0;
	error = window->host.css_animation_control(window->host.context, window->document, serial, (int)operation, time_ms / 1000.0, &elapsed);
	if (operation == 0) {
		*result = error == 0 ? vm_value_number(elapsed * 1000.0) : VM_VALUE_NULL;
		return 0;
	}
	if (error == 0)
		*result = vm_value_int32(0);
	else if (error == EINVAL)
		*result = vm_value_int32(-2);
	else
		*result = vm_value_int32(-1);
	return 0;
}

/*
 * cssAnimationSync(root, serial, lastRevision, lastTime):
 * When serial is 0, returns [revision, motionTime] when clean or null when dirty.
 * When serial is non-zero, returns true when style and motion state are unchanged since
 * (lastRevision, lastTime), [revision, motionTime, 0] when gone, or
 * [revision, motionTime, 1, currentTimeMs, startTimeMs, playState, pending, delayMs, durationMs, index, timeline].
 */
static int
prelude_css_animation_sync(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *root;
	struct css_motion_listed item;
	vm_value parts[11];
	uint32_t serial;
	uint32_t revision;
	double motion_time;
	int play_state;
	int synced;
	int status;
	size_t part_index;

	UNUSED_PARAMETER(this_value);

	/* Defaults to null when no host sync hook is available. */
	*result = VM_VALUE_NULL;
	if (count < 2U)
		return 0;

	/* Initializes and pins the output slots before allocating any array. */
	for (part_index = 0U; part_index < 11U; part_index++)
		parts[part_index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 11U);

	/* Parses serial and optional previous sync stamp arguments. */
	status = vm_to_uint32(realm, args[1], &serial);
	if (status != 0)
		return status;
	revision = 0U;
	motion_time = 0.0;
	if (count >= 4U) {
		status = vm_to_uint32(realm, args[2], &revision);
		if (status != 0)
			return status;
		status = vm_to_number(realm, args[3], &motion_time);
		if (status != 0)
			return status;
	}

	/* Resolves the owning window from root or the caller's realm. */
	root = bind_node_of(args[0]);
	window = bind_window_of(realm);
	if (root != NULL &&
	    root->document != NULL &&
	    root->document->view != NULL)
		window = root->document->view;
	if (window == NULL ||
	    window->host.css_animation_sync == NULL ||
	    window->detached)
		return 0;

	/* Queries the host for either the current clean stamp or one serial's updated state. */
	memset(&item, 0, sizeof(item));
	synced = window->host.css_animation_sync(window->host.context,
						 root,
						 serial,
						 &revision,
						 &motion_time,
						 serial != 0U ? &item : NULL);
	if (serial == 0U) {
		if (revision == 0U)
			return 0;
		parts[0] = vm_value_number((double)revision);
		parts[1] = vm_value_number(motion_time);
		status = js_builtin_array(realm, parts, 2U, result);
		if (status != 0)
			return status;

		/* Succeeded: returned current clean stamp. */
		return 0;
	}

	/* Fast path: style and motion state are unchanged since the caller's last sync. */
	if (synced == 0) {
		*result = VM_VALUE_TRUE;
		return 0;
	}

	/* Serial is no longer active in the motions table. */
	if (synced < 0) {
		parts[0] = vm_value_number((double)revision);
		parts[1] = vm_value_number(motion_time);
		parts[2] = vm_value_int32(0);
		status = js_builtin_array(realm, parts, 3U, result);
		if (status != 0)
			return status;

		/* Succeeded: reported missing serial with updated stamp. */
		return 0;
	}

	/* Packs the synced entry fields into the response array. */
	play_state = 0;
	if (item.paused)
		play_state = 1;
	else if (item.finished)
		play_state = 2;
	parts[0] = vm_value_number((double)revision);
	parts[1] = vm_value_number(motion_time);
	parts[2] = vm_value_int32(1);
	parts[3] = !item.transition && !item.resolved ? VM_VALUE_NULL : vm_value_number(item.elapsed * 1000.0);
	parts[4] = item.paused || item.pending || (!item.transition && !item.resolved) ? VM_VALUE_NULL : vm_value_number(item.start * 1000.0);
	parts[5] = vm_value_int32(play_state);
	parts[6] = item.pending ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	parts[7] = vm_value_number(item.delay * 1000.0);
	parts[8] = vm_value_number(item.duration * 1000.0);
	parts[9] = vm_value_int32(item.index);
	parts[10] = vm_value_number((double)item.timeline);
	status = js_builtin_array(realm, parts, 11U, result);
	if (status != 0)
		return status;

	/* Succeeded: returned synced animation state. */
	return 0;
}

/*
 * Queries the CSS animation of an element (args[0]) and a serial (args[1]), its document's layout brought up to date;
 * returns 1 when it is found.
 */
static int
prelude_css_animation_query(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	struct css_motion_listed *item)
{
	struct bind_window *window;
	struct dom_node *root;
	uint32_t serial;
	uint32_t revision;
	double motion_time;
	int status;

	if (count < 2U)
		return 0;
	status = vm_to_uint32(realm, args[1], &serial);
	if (status != 0 || serial == 0U)
		return 0;

	/* The window of the element's document, as cssAnimationSync finds it. */
	root = bind_node_of(args[0]);
	window = bind_window_of(realm);
	if (root != NULL && root->document != NULL && root->document->view != NULL)
		window = root->document->view;
	if (window == NULL || window->host.css_animation_sync == NULL || window->detached)
		return 0;

	/* A stamp of 0 always queries. */
	revision = 0U;
	motion_time = 0.0;
	memset(item, 0, sizeof(*item));
	return window->host.css_animation_sync(window->host.context, root, serial, &revision, &motion_time, item) > 0;
}

/*
 * cssTimeline(element, serial): the progress timeline a CSS animation runs along, or null when it runs along the
 * document's (or is gone): [what it is (0 none, 1 scroll(), 2 view()), axis, source (the element, true for the
 * document's scroller, or null), subject or null, percent or null, a view timeline's start and end in pixels or null].
 */
static int
prelude_css_timeline(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct css_motion_listed item;
	struct bind_window *window;
	const struct dom_element *elements[2];
	vm_value parts[7];
	double numbers[3];
	size_t index;
	int status;
	int found;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	found = prelude_css_animation_query(realm, args, count, &item);
	if (!found || item.timeline == 0U)
		return 0;

	for (index = 0; index < 7U; index++)
		parts[index] = VM_VALUE_NULL;
	vm_pin_local_values(realm->heap, parts, 7U);
	parts[0] = vm_value_int32(item.timeline_kind);
	parts[1] = vm_value_int32(item.timeline_axis);

	/* The source and the subject are wrapped in their own document's window. */
	elements[0] = item.source;
	elements[1] = item.subject;
	for (index = 0; index < 2U; index++) {
		if (elements[index] == NULL)
			continue;
		window = bind_window_of(realm);
		if (elements[index]->node.document->view != NULL)
			window = elements[index]->node.document->view;
		status = bind_wrap(window, (struct dom_node *)&elements[index]->node, &parts[2U + index]);
		if (status != 0)
			return status;
	}
	if (item.source_document)
		parts[2] = VM_VALUE_TRUE;

	numbers[0] = item.percent;
	numbers[1] = item.edge_start;
	numbers[2] = item.edge_end;
	for (index = 0; index < 3U; index++) {
		if (!isnan(numbers[index]))
			parts[4U + index] = vm_value_number(numbers[index]);
	}
	return js_builtin_array(realm, parts, 7U, result);
}

/*
 * cssAnimationTiming(element, serial): [delay, duration, iterations, end, written, boundary] of a CSS animation as it
 * runs, in its timeline's time (milliseconds, or thousandths of a percent on a progress timeline), written being false
 * for an auto duration and boundary true when its progress timeline stands at a boundary; null when it is gone.
 */
static int
prelude_css_animation_timing(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct css_motion_listed item;
	vm_value parts[6];
	double iterations;
	double end;
	int found;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	found = prelude_css_animation_query(realm, args, count, &item);
	if (!found)
		return 0;

	/* A negative count is endless. */
	iterations = item.iterations < 0.0 ? HUGE_VAL : item.iterations;
	end = item.delay + (item.duration > 0.0 ? item.duration * iterations : 0.0);
	if (end < 0.0)
		end = 0.0;
	parts[0] = vm_value_number(item.delay * 1000.0);
	parts[1] = vm_value_number(item.duration * 1000.0);
	parts[2] = vm_value_number(iterations);
	parts[3] = vm_value_number(end * 1000.0);
	parts[4] = item.written ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	parts[5] = item.boundary ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return js_builtin_array(realm, parts, 6U, result);
}

/*
 * cssKeyframeOffset(element, serial, range, percent): the offset, among a CSS animation's keyframes, of the point that
 * percentage into a range of its timeline (below 0 and above 1 too), or null while the timeline is inactive, the
 * animation's range has no length or the animation runs along the document's timeline (or is gone).  range is the range
 * name's number.
 */
static int
prelude_css_keyframe_offset(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct css_motion_listed item;
	double offset;
	double percent;
	uint32_t range;
	int status;
	int found;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	if (count < 4U)
		return 0;
	status = vm_to_uint32(realm, args[2], &range);
	if (status != 0)
		return status;
	status = vm_to_number(realm, args[3], &percent);
	if (status != 0)
		return status;
	if (range < (uint32_t)CSS_RANGE_COVER || range > (uint32_t)CSS_RANGE_SCROLL)
		return 0;

	/* Only a sampled and active timeline gives its ranges places. */
	found = prelude_css_animation_query(realm, args, count, &item);
	if (!found || item.sample == NULL)
		return 0;
	found = css_timeline_keyframe_offset(item.sample, (int)range, (float)(percent / 100.0), &offset);
	if (found)
		*result = vm_value_number(offset);
	return 0;
}

/*
 * cssAnimationRange(element, serial, end, text): an edge (end true: the end) of
 * a CSS animation's range.  Without a text, "normal" or [range name's number,
 * offset, "percent" | "px" | "calc"] ("calc": the percentage, then the pixels
 * after it).  With one, writes it and gives whether the text was read.
 */
static int
prelude_css_animation_range(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct css_motion_listed item;
	const struct css_length *offset;
	vm_value parts[4];
	uint32_t serial;
	double percent;
	double pixels;
	const char *kind;
	unsigned made;
	unsigned at;
	int status;
	int found;
	int end;

	UNUSED_PARAMETER(this_value);
	end = count >= 3U && args[2] == VM_VALUE_TRUE;
	if (count >= 4U && args[3] != VM_VALUE_UNDEFINED) {
		*result = VM_VALUE_NULL;
		status = vm_to_uint32(realm, args[1], &serial);
		if (status != 0)
			return status;
		return prelude_css_range_write(args, serial, end, args[3], result);
	}

	/* normal, and an animation that is gone. */
	found = prelude_css_animation_query(realm, args, count, &item);
	offset = found ? &item.range[end].offset : NULL;
	if (!found || item.range[end].name == CSS_RANGE_NORMAL)
		return bind_string(realm, "normal", result);

	/* The offset: a percentage, pixels, or both (a calculation is read at two bases, as it is linear). */
	percent = 0.0;
	pixels = 0.0;
	made = 3U;
	if (offset->unit == CSS_UNIT_PERCENT && offset->offset == 0.0f) {
		kind = "percent";
		percent = offset->value;
	} else if (offset->unit == CSS_UNIT_PX) {
		kind = "px";
		percent = offset->value / item.range_zoom;
	} else {
		kind = "calc";
		made = 4U;
		pixels = css_length_at(offset, 0.0f) / item.range_zoom;
		percent = css_length_at(offset, 100.0f) - css_length_at(offset, 0.0f);
	}
	for (at = 0U; at < 4U; at++)
		parts[at] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 4U);
	status = bind_string(realm, kind, &parts[2]);
	if (status != 0)
		return status;
	parts[0] = vm_value_int32(item.range[end].name);
	parts[1] = vm_value_number(percent);
	parts[3] = vm_value_number(pixels);
	return js_builtin_array(realm, parts, made, result);
}

/*
 * Writes a script's text of an edge of a CSS animation's range: *result is
 * true once written, false for a text that is not read, and stays null where
 * nothing takes a write (no document view, a detached window, no box).
 */
static int
prelude_css_range_write(
	const vm_value *args,
	uint32_t serial,
	int end,
	vm_value text,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct wb_units units;
	int status;
	int error;

	/* The element, and its document's window, which may take no write (no document view, a detached one). */
	node = bind_node_of(args[0]);
	if (node == NULL || node->type != DOM_ELEMENT || node->document == NULL || !vm_value_is_string(text))
		return 0;
	window = node->document->view;
	if (window == NULL || window->host.css_animation_range == NULL || window->detached)
		return 0;
	wb_units_init(&units);
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(text), &units);
	if (status != 0)
		goto cleanup;
	error = window->host.css_animation_range(window->host.context, (struct dom_element *)node, serial, end, units.data, units.length);
	if (error == ENOMEM)
		status = ENOMEM;
	else if (error == 0 || error == EINVAL)
		*result = vm_value_boolean(error == 0);

cleanup:
	wb_units_release(&units);
	return status;
}

/*
 * timelinePercent(value): the number of a CSSUnitValue in percent, or null for anything else.
 */
static int
prelude_timeline_percent(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value value;

	UNUSED_PARAMETER(this_value);
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &value);
	value = js_argument(args, count, 0);
	*result = VM_VALUE_NULL;
	return bind_surface_group_call(realm, "CSSUnitValue", "percentOf", &value, 1U, result);
}

/*
 * cssTransitionEndpoints(element, pseudo, serial): returns a two-element array [from, to]
 * holding the computed endpoint strings of the active CSS transition identified by serial,
 * or null when no matching transition is active or its property cannot be serialized.
 */
static int
prelude_css_transition_endpoints(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_box box;
	const struct bind_box *box_ptr;
	struct dom_node *node;
	struct dom_element *element;
	struct css_style *from;
	struct css_style *to;
	struct vm_string *pseudo_string;
	struct wb_units from_units;
	struct wb_units to_units;
	const char *property_name;
	vm_value parts[2];
	uint32_t serial;
	int pseudo;
	int property;
	int styled;
	int needs_box;
	int has_box;
	int written_from;
	int written_to;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Defaults to null when the transition cannot be resolved. */
	*result = VM_VALUE_NULL;
	if (count < 3U)
		return 0;

	/* Initializes and pins local string slots across allocations that may trigger garbage collection. */
	parts[0] = VM_VALUE_UNDEFINED;
	parts[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 2U);

	/* Reads the transition serial argument. */
	status = vm_to_uint32(realm, args[2], &serial);
	if (status != 0)
		return status;

	/* Rejects a zero serial, which never names an active transition. */
	if (serial == 0U)
		return 0;

	/* Resolves the optional pseudo-element argument via the shared pseudo-element table. */
	pseudo = CSS_PSEUDO_ELEMENT_NONE;
	if (args[1] != VM_VALUE_NULL && args[1] != VM_VALUE_UNDEFINED) {
		status = vm_to_string(realm, args[1], &pseudo_string);
		if (status != 0)
			return status;
		pseudo = prelude_pseudo_from_string(pseudo_string);
	}

	/* Resolves the target element and its owning window. */
	node = bind_node_of(args[0]);
	element = NULL;
	if (node != NULL && node->type == DOM_ELEMENT)
		element = (struct dom_element *)node;
	window = bind_window_of(realm);
	if (node != NULL &&
	    node->document != NULL &&
	    node->document->view != NULL)
		window = node->document->view;

	/* Stops when no active page host can answer transition endpoint queries. */
	if (window == NULL ||
	    window->host.css_transition_endpoints == NULL ||
	    window->detached)
		return 0;

	/* Allocates the start endpoint style separately so each allocation is checked individually. */
	from = malloc(sizeof(*from));
	if (from == NULL)
		return ENOMEM;

	/* Allocates the end endpoint style separately. */
	to = malloc(sizeof(*to));
	if (to == NULL) {
		free(from);
		return ENOMEM;
	}

	/* Initializes the output buffers and probes which property the active transition targets. */
	wb_units_init(&from_units);
	wb_units_init(&to_units);
	status = 0;
	memset(from, 0, sizeof(*from));
	memset(to, 0, sizeof(*to));
	property_name = NULL;
	error = window->host.css_transition_endpoints(window->host.context,
						      window->document,
						      serial,
						      from,
						      to,
						      &property_name);
	if (error != 0 || property_name == NULL)
		goto cleanup;

	/* Maps the property name to a computed-style property identifier. */
	property = bind_computed_property(property_name, NULL);
	if (property <= 0)
		goto cleanup;

	/* Fetches the layout box before borrowing endpoint pointers, because layout may free the transition run. */
	box_ptr = NULL;
	needs_box = 0;
	error = strcmp(property_name, "transform");
	if (error == 0) {
		needs_box = 1;
	} else {
		error = strcmp(property_name, "transform-origin");
		if (error == 0) {
			needs_box = 1;
		} else {
			error = strcmp(property_name, "perspective-origin");
			if (error == 0)
				needs_box = 1;
		}
	}

	/* Queries the target's layout box only when the transitioned property resolves against box size. */
	if (needs_box && element != NULL) {
		memset(&box, 0, sizeof(box));
		has_box = 0;
		if (pseudo != CSS_PSEUDO_ELEMENT_NONE && window->host.pseudo_box != NULL)
			has_box = window->host.pseudo_box(window->host.context, &element->node, pseudo, &box);
		else if (pseudo == CSS_PSEUDO_ELEMENT_NONE && window->host.node_box != NULL)
			has_box = window->host.node_box(window->host.context, &element->node, &box);
		if (has_box)
			box_ptr = &box;
	}

	/* Stops when layout detached the owning window. */
	if (window->detached)
		goto cleanup;

	/* Seeds both endpoint styles from the target's computed style after any layout has settled. */
	memset(from, 0, sizeof(*from));
	styled = 0;
	if (element != NULL && pseudo == CSS_PSEUDO_ELEMENT_NONE) {
		if (window->host.computed_style != NULL)
			error = window->host.computed_style(window->host.context, element, from);
		else
			error = bind_style_context_compute(window, element, from);
		if (error == 0)
			styled = 1;
	} else if (element != NULL && pseudo != CSS_PSEUDO_ELEMENT_NONE) {
		if (window->host.vt_pseudo_style != NULL)
			error = window->host.vt_pseudo_style(window->host.context, element, pseudo, NULL, from);
		else
			error = bind_style_context_compute_pseudo(window, element, pseudo, NULL, from);
		if (error == 0)
			styled = 1;
	}

	/* Falls back to a zeroed unit-zoom style when the element has no computed style available. */
	if (!styled) {
		memset(from, 0, sizeof(*from));
		from->zoom_eff = 1.0f;
	}

	/* Copies the resolved baseline style to the destination endpoint before filling endpoints. */
	*to = *from;

	/* Fetches live transition endpoints immediately before serialization so no layout can invalidate borrowed lists. */
	property_name = NULL;
	error = window->host.css_transition_endpoints(window->host.context,
						      window->document,
						      serial,
						      from,
						      to,
						      &property_name);
	if (error != 0 || property_name == NULL)
		goto cleanup;

	/* Confirms the resolved property identifier for the live transition entry. */
	property = bind_computed_property(property_name, NULL);
	if (property <= 0)
		goto cleanup;

	/* Serializes the start endpoint first and stops early on failure. */
	written_from = bind_computed_property_text(from, box_ptr, property, &from_units);
	if (!written_from)
		goto cleanup;

	/* Serializes the end endpoint value. */
	written_to = bind_computed_property_text(to, box_ptr, property, &to_units);
	if (!written_to)
		goto cleanup;

	/* Converts both serialized UTF-16 unit buffers into pinned JS strings. */
	status = bind_units(realm, from_units.data, from_units.length, &parts[0]);
	if (status != 0)
		goto cleanup;
	status = bind_units(realm, to_units.data, to_units.length, &parts[1]);
	if (status != 0)
		goto cleanup;

	/* Publishes the two-element array [from, to] to the caller. */
	status = js_builtin_array(realm, parts, 2U, result);

cleanup:
	wb_units_release(&to_units);
	wb_units_release(&from_units);
	free(to);
	free(from);

	/* Propagates any allocation or array-construction error. */
	if (status != 0)
		return status;

	/* Succeeded: result holds either [from, to] or null. */
	return 0;
}

/*
 * transitionChange(declaration, name, out): the last change the page's styles saw of a property the prelude moves (by its CSS name) of
 * a computed declaration's element: its value before the change, with its number and the seconds its transition has run in out[0]
 * and out[1]; null when none was seen; undefined when the page cannot tell.
 */
static int
prelude_transition_change(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	vm_value out;
	const uint16_t *from;
	uint16_t *copy;
	size_t length;
	char name[64];
	double elapsed;
	uint32_t serial;
	uint32_t index;
	uint16_t unit;
	int found;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &out);

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 3U || !vm_value_is_object(args[2]))
		return 0;
	out = vm_value_cell(vm_object_of(args[2]));

	/* The property's name, in ASCII. */
	status = vm_to_string(realm, args[1], &string);
	if (status != 0)
		return status;
	if (string->length >= sizeof(name))
		return 0;
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit == 0 || unit > 0x7fU)
			return 0;
		name[index] = (char)unit;
	}
	name[index] = '\0';

	/* The change, the numbers first (the string is made last). */
	found = bind_computed_transition_change(realm, args[0], name, &serial, &elapsed, &from, &length);
	if (found < 0)
		return 0;
	if (found == 0) {
		*result = VM_VALUE_NULL;
		return 0;
	}
	/* The value is the style's (borrowed): it is copied before the calls that allocate. */
	copy = malloc((length != 0U ? length : 1U) * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	if (length != 0U)
		memcpy(copy, from, length * sizeof(*copy));
	status = vm_object_define(realm->heap, vm_object_of(out), vm_value_int32(0), vm_value_number((double)serial), VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = vm_object_define(realm->heap, vm_object_of(out), vm_value_int32(1), vm_value_number(elapsed), VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = bind_units(realm, copy, length, result);
	free(copy);
	return status;
}

/*
 * cssColor(text): the 8-bit color (0xAARRGGBB) of a CSS color's text, for the blends of the colors written in a space of
 * their own (lab(), oklch(), color()); undefined for no color and for currentcolor.
 */
static int
prelude_css_color(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	uint32_t color;
	int current;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 1U)
		return 0;

	/* The text's units, parsed as a color. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, args[0], &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	status = css_canvas_color(units.data, units.length, &color, &current);
	wb_units_release(&units);
	if (status == ENOMEM)
		return status;
	if (status != 0 || current)
		return 0;

	/* Succeeded: the color as a number. */
	*result = vm_value_double((double)color);
	return 0;
}

/* viewTransitionPseudoName(element, number): the text of the view transition's pseudo-element a number of the page's stands for, '' when none. */
static int
prelude_view_transition_pseudo_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_window *window;
	struct dom_node *node;
	struct vm_string *empty;
	uint32_t pseudo;
	int status;

	UNUSED_PARAMETER(this_value);
	status = vm_to_uint32(realm, js_argument(args, count, 1), &pseudo);
	if (status != 0)
		return status;
	node = bind_node_of(js_argument(args, count, 0));
	*result = VM_VALUE_EMPTY;
	if (node != NULL && node->type == DOM_ELEMENT) {
		window = node->document != NULL && node->document->view != NULL ? node->document->view : bind_window_of(realm);
		status = prelude_transition_pseudo_string(realm, window, (const struct dom_element *)node, (int)pseudo, result);
		if (status != 0)
			return status;
	}
	if (*result != VM_VALUE_EMPTY)
		return 0;

	/* None: the empty string. */
	empty = vm_string_from_utf8(realm->heap, "", 0U);
	if (empty == NULL)
		return ENOMEM;
	*result = vm_value_cell(&empty->cell);
	return 0;
}

/*
 * viewTransitionKeyframes(element, name): the keyframes of the user agent's rule of a name for a view transition pseudo-element
 * (the declarations at the start, a line break, those at the end), or '' when it has no rule of the name.
 */
static int
prelude_view_transition_keyframes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_window *window;
	struct vm_string *name;
	struct vm_string *string;
	struct dom_node *node;
	struct wb_units units;
	int status;

	/* The name, which nothing the host reads takes from the collector (it makes no cell). */
	UNUSED_PARAMETER(this_value);
	status = vm_to_string(realm, js_argument(args, count, 1), &name);
	if (status != 0)
		return status;
	wb_units_init(&units);
	node = bind_node_of(js_argument(args, count, 0));
	status = ENOENT;
	if (node != NULL && node->type == DOM_ELEMENT) {
		window = node->document != NULL && node->document->view != NULL ? node->document->view : bind_window_of(realm);
		if (window != NULL && window->host.view_transition_keyframes != NULL)
			status = window->host.view_transition_keyframes(window->host.context, (const struct dom_element *)node, name, &units);
	}

	/* The text, empty for none. */
	if (status == ENOENT) {
		wb_units_clear(&units);
		status = 0;
	}
	if (status == 0) {
		string = vm_string_from_units(realm->heap, units.data, units.length);
		if (string == NULL)
			status = ENOMEM;
		else
			*result = vm_value_cell(&string->cell);
	}
	wb_units_release(&units);
	return status;
}

/*
 * Makes the string of a view transition's pseudo-element by the number the motions keep it by, in an element's document, as
 * the window's page names it; *result is left VM_VALUE_EMPTY when it has none.
 */
static int
prelude_transition_pseudo_string(
	struct vm_realm *realm,
	const struct bind_window *window,
	const struct dom_element *element,
	int pseudo,
	vm_value *result)
{
	struct wb_units units;
	struct vm_string *string;
	int status;

	*result = VM_VALUE_EMPTY;
	if (window == NULL || window->host.view_transition_pseudo_name == NULL)
		return 0;
	wb_units_init(&units);
	status = window->host.view_transition_pseudo_name(window->host.context, element, pseudo, &units);
	if (status == 0) {
		string = vm_string_from_units(realm->heap, units.data, units.length);
		if (string == NULL)
			status = ENOMEM;
		else
			*result = vm_value_cell(&string->cell);
	} else if (status == ENOENT) {
		status = 0;
	}
	wb_units_release(&units);
	return status;
}

/* sheetMark(element): the style element is the holder of a constructed sheet, which has a sheet while detached. */
static int
prelude_sheet_mark(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node != NULL && node->type == DOM_ELEMENT)
		((struct dom_element *)node)->constructed_sheet = 1;
	return 0;
}

/* sheetAdopt(root, element...): the constructed sheets (their holders) the document or shadow root adopts, in order. */
static int
prelude_sheet_adopt(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element **elements;
	size_t made;
	unsigned index;
	int status;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	root = bind_node_of(js_argument(args, count, 0));
	if (root == NULL)
		return 0;
	elements = calloc(count, sizeof(*elements));
	if (elements == NULL)
		return ENOMEM;
	made = 0;
	for (index = 1; index < count; index++) {
		node = bind_node_of(args[index]);
		if (node != NULL && node->type == DOM_ELEMENT)
			elements[made++] = (struct dom_element *)node;
	}
	status = dom_adopted_set(root, elements, made);
	free(elements);
	return status;
}

/* sheetAdoptedCount(root): the number of constructed sheets currently adopted by the document or shadow root. */
static int
prelude_sheet_adopted_count(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *root;
	const struct dom_adopted *adopted;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(0);
	root = bind_node_of(js_argument(args, count, 0));
	if (root == NULL)
		return 0;
	adopted = dom_adopted_sheets(root);
	if (adopted != NULL)
		*result = vm_value_int32((int32_t)adopted->count);
	return 0;
}

/*
 * scriptAnimation(element, id, keyframes, duration, delay, iterations, direction, fill, easing, composite, current, state, rate): sets what
 * an animation a script gave an element (Element.animate) of a number shows: the block of an @keyframes rule, its timing
 * (milliseconds; iterations Infinity for an endless one; direction 0 to 3 as animation-direction's; fill 1 backwards, 2 forwards, 3
 * both; composite 0 replace, 1 add, 2 accumulate), the easing of its whole iteration and the time it is at (milliseconds), which
 * runs (state 1) at the playback rate (1 when not given) or is held (2).  scriptAnimation(element, id) ends it.
 */
static int
prelude_script_animation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_element *element;
	struct css_animation timing;
	struct vm_string *text;
	struct wb_buffer easing;
	uint16_t *units;
	double number[8];
	double rate;
	uint32_t id;
	size_t unit_count;
	size_t index;
	int present;
	int status;
	int at;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 2U)
		return 0;
	node = bind_node_of(args[0]);
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	window = bind_window_of(realm);
	if (node->document != NULL && node->document->view != NULL)
		window = node->document->view;

	/* One set in the page's document is ended in the page wherever its element went since (a frame's window keeps none). */
	if (count < 12U && window->host.script_animation == NULL)
		window = prelude_top_window(realm, window);
	if (window == NULL || window->host.script_animation == NULL || window->detached)
		return 0;
	status = vm_to_uint32(realm, args[1], &id);
	if (status != 0)
		return status;
	if (count < 12U)
		return window->host.script_animation(window->host.context, element, id, NULL, 0, NULL, NULL, 0.0, 1.0, 0);

	/* The keyframes' units. */
	status = vm_to_string(realm, args[2], &text);
	if (status != 0)
		return status;
	unit_count = text->length;
	units = malloc((unit_count != 0U ? unit_count : 1U) * sizeof(*units));
	if (units == NULL)
		return ENOMEM;
	for (index = 0; index < unit_count; index++)
		units[index] = vm_string_at(text, index);

	/* The numbers of the timing: duration, delay, iterations, direction, fill, (easing), composite, current, state. */
	for (at = 0; at < 8 && status == 0; at++)
		status = vm_to_number(realm, args[at < 5 ? 3 + at : 4 + at], &number[at]);

	/* The playback rate follows the state. */
	rate = 1.0;
	if (status == 0 && count >= 13U)
		status = vm_to_number(realm, args[12], &rate);
	if (status != 0) {
		free(units);
		return status;
	}
	memset(&timing, 0, sizeof(timing));
	timing.duration = number[0] > 0.0 ? (float)(number[0] / 1000.0) : 0.0f;
	timing.delay = isfinite(number[1]) ? (float)(number[1] / 1000.0) : 0.0f;
	timing.iterations = isinf(number[2]) ? -1.0f : (number[2] >= 0.0 ? (float)number[2] : 1.0f);
	timing.direction = number[3] >= 0.0 && number[3] <= 3.0 ? (int)number[3] : 0;
	timing.backwards = ((int)number[4] & 1) != 0;
	timing.forwards = ((int)number[4] & 2) != 0;
	timing.composite = number[5] >= 0.0 && number[5] <= 2.0 ? (int)number[5] : 0;
	wb_buffer_init(&easing);
	status = prelude_utf8_argument(args, count, 8U, &easing, &present);
	if (status == 0)
		status = window->host.script_animation(window->host.context, element, id, units, unit_count, &timing,
		    present ? wb_buffer_string(&easing) : NULL, isfinite(number[6]) ? number[6] / 1000.0 : 0.0, rate, number[7] == 2.0 ? 2 : 1);
	wb_buffer_release(&easing);
	free(units);
	return status;
}

/*
 * scriptAnimationTime(element, id, current, edge): holds what an animation a script gave an element of a number shows at another time
 * current (milliseconds), its progress timeline standing at its boundary (edge) or not; true when it shows another value.
 */
static int
prelude_script_animation_time(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_element *element;
	double current;
	uint32_t id;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(0);
	if (count < 4U)
		return 0;
	node = bind_node_of(args[0]);
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;

	/* The window whose motions keep it, as scriptAnimation's. */
	window = bind_window_of(realm);
	if (node->document != NULL && node->document->view != NULL)
		window = node->document->view;
	if (window->host.script_animation_time == NULL)
		window = prelude_top_window(realm, window);
	if (window == NULL || window->host.script_animation_time == NULL || window->detached)
		return 0;
	status = vm_to_uint32(realm, args[1], &id);
	if (status != 0)
		return status;
	status = vm_to_number(realm, args[2], &current);
	if (status != 0)
		return status;
	if (!isfinite(current))
		return 0;
	*result = vm_value_boolean(window->host.script_animation_time(window->host.context, element, id, current / 1000.0, vm_to_boolean(args[3])));
	return 0;
}

/* easing(text): the computed text of an easing a script wrote (linear() with every point's position), or null when it is none. */
static int
prelude_easing(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	struct wb_buffer text;
	vm_value value;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	value = js_argument(args, count, 0);
	if (!vm_value_is_string(value))
		return 0;

	/* The units are copied before anything is made on the heap. */
	wb_units_init(&units);
	wb_buffer_init(&text);
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), &units);
	if (status == 0)
		status = css_timing_canonical(units.data, units.length, &text);
	if (status == 0)
		status = bind_string(realm, wb_buffer_string(&text), result);
	if (status == EINVAL)
		status = 0;
	wb_units_release(&units);
	wb_buffer_release(&text);
	return status;
}

/* ease(text, x): the value of an easing's computed text at a progress. */
static int
prelude_ease(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer text;
	double progress;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_number(realm, js_argument(args, count, 1), &progress);
	if (status != 0)
		return status;
	wb_buffer_init(&text);
	status = prelude_utf8_argument(args, count, 0, &text, &present);
	if (status == 0 && present)
		progress = (double)css_timing_ease((float)progress, wb_buffer_string(&text));
	if (status == 0)
		*result = vm_value_number(progress);
	wb_buffer_release(&text);
	return status;
}

/* viewTransitionStyle(pseudo, name, declarations): what a script's animation gives a view transition pseudo-element now. */
static int
prelude_view_transition_style(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *name;
	struct wb_buffer text;
	uint32_t pseudo;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 3U)
		return 0;
	window = bind_window_of(realm);
	if (window->host.view_transition_style == NULL)
		return 0;
	status = vm_to_uint32(realm, args[0], &pseudo);
	if (status != 0)
		return status;
	status = vm_to_string(realm, args[1], &name);
	if (status != 0)
		return status;
	name = vm_atom(realm->heap, name);
	if (name == NULL)
		return ENOMEM;
	wb_buffer_init(&text);
	status = prelude_utf8_argument(args, count, 2U, &text, &present);
	if (status == 0)
		window->host.view_transition_style(window->host.context, (int)pseudo, name, wb_buffer_string(&text));
	wb_buffer_release(&text);
	return status;
}

/* Context for resolving relative URLs in a property registered by CSS.registerProperty. */
struct prelude_property_url_context {
	struct vm_heap *heap;
	struct net_url base;
};

/* Resolves one URL token against the document base URL for CSS.registerProperty. */
static int
prelude_resolve_property_url(
	void *argument,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct prelude_property_url_context *context;
	int error;

	context = argument;
	error = bind_resolve_css_url(context->heap, &context->base, url, resolved);
	if (error != 0)
		return error;

	/* Succeeded: the URL was resolved against the document's base. */
	return 0;
}

/*
 * propertyRule(prelude, body): parses an @property rule into [name, syntax, inherits, initialValue] (initialValue is null
 * when omitted), or returns null when the rule is invalid.
 */
static int
prelude_property_rule(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value array;
	vm_value item;
	struct vm_string *string;
	struct vm_cell *root;
	struct wb_units prelude;
	struct wb_units body;
	struct wb_units name;
	struct wb_units syntax;
	struct wb_units initial;
	size_t mark;
	int inherits;
	int has_initial;
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	wb_units_init(&prelude);
	wb_units_init(&body);
	wb_units_init(&name);
	wb_units_init(&syntax);
	wb_units_init(&initial);
	status = vm_to_string(realm, js_argument(args, count, 0), &string);
	if (status == 0)
		status = vm_string_append_units(string, &prelude);
	if (status == 0)
		status = vm_to_string(realm, js_argument(args, count, 1), &string);
	if (status == 0)
		status = vm_string_append_units(string, &body);
	valid = 0;
	inherits = 0;
	has_initial = 0;
	if (status == 0)
		status = css_property_rule_parse(realm->heap, prelude.data, prelude.length, body.data, body.length,
		    &name, &syntax, &inherits, &initial, &has_initial, &valid);
	wb_units_release(&prelude);
	wb_units_release(&body);
	if (status != 0 || !valid) {
		wb_units_release(&name);
		wb_units_release(&syntax);
		wb_units_release(&initial);
		return status;
	}

	/* Builds [name, syntax, inherits, initialValue] with GC rooting around allocations. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0) {
		wb_units_release(&name);
		wb_units_release(&syntax);
		wb_units_release(&initial);
		return vm_pin_return(realm->heap, mark, status);
	}
	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	root = vm_value_as_cell(array);
	string = vm_string_from_units(realm->heap, name.data, name.length);
	if (string == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(0), vm_value_cell(&string->cell), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;
	string = vm_string_from_units(realm->heap, syntax.data, syntax.length);
	if (string == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(1), vm_value_cell(&string->cell), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;
	status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(2), vm_value_boolean(inherits != 0), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;
	if (has_initial) {
		string = vm_string_from_units(realm->heap, initial.data, initial.length);
		if (string == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		item = vm_value_cell(&string->cell);
	} else {
		item = VM_VALUE_NULL;
	}
	status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(3), item, VM_PROPERTY_DEFAULT);
	if (status == 0)
		*result = vm_value_cell(&vm_object_now(vm_object_of(array))->cell);

cleanup:
	vm_heap_remove_root(realm->heap, &root);
	wb_units_release(&name);
	wb_units_release(&syntax);
	wb_units_release(&initial);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * viewTransitionRule(prelude, body): parses an @view-transition rule into [navigation, types]; navigation is "auto",
 * "none" or "" when the rule gives none, types an array of the given types (null when the rule gives no types).  Returns
 * null when the rule is invalid.
 */
static int
prelude_view_transition_rule(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units prelude;
	struct wb_units body;
	struct wb_vector types;
	struct vm_string *string;
	const char *word;
	vm_value array;
	vm_value list;
	vm_value item;
	size_t mark;
	size_t index;
	int navigation;
	int has_types;
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	wb_units_init(&prelude);
	wb_units_init(&body);
	wb_vector_init(&types, sizeof(struct vm_string *));
	status = vm_to_string(realm, js_argument(args, count, 0), &string);
	if (status == 0)
		status = vm_string_append_units(string, &prelude);
	if (status == 0)
		status = vm_to_string(realm, js_argument(args, count, 1), &string);
	if (status == 0)
		status = vm_string_append_units(string, &body);

	/* The engine's grammar reads the two texts; the types it gives are atoms. */
	navigation = CSS_VIEW_TRANSITION_UNSET;
	has_types = 0;
	valid = 0;
	if (status == 0)
		status = css_view_transition_rule_parse(realm->heap, prelude.data, prelude.length, body.data, body.length,
		    &navigation, &types, &has_types, &valid);
	wb_units_release(&prelude);
	wb_units_release(&body);
	if (status != 0 || !valid) {
		wb_vector_release(&types);
		return status;
	}

	/* The two arrays, pinned while the strings go in. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &item);
	list = VM_VALUE_NULL;
	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto unpinned;
	}

	/* The navigation word goes first. */
	word = "";
	if (navigation == CSS_VIEW_TRANSITION_AUTO)
		word = "auto";
	else if (navigation == CSS_VIEW_TRANSITION_NONE)
		word = "none";
	string = vm_string_from_utf8(realm->heap, word, strlen(word));
	if (string == NULL) {
		status = ENOMEM;
		goto unpinned;
	}
	item = vm_value_cell(&string->cell);
	status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(0), item, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto unpinned;

	/* The types, when the rule gives them. */
	if (has_types) {
		list = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
		if (list == VM_VALUE_EMPTY) {
			status = ENOMEM;
			goto unpinned;
		}
	}
	for (index = 0; index < types.count; index++) {
		item = vm_value_cell(&(*(struct vm_string **)wb_vector_at(&types, index))->cell);
		status = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32((int32_t)index), item, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto unpinned;
	}
	status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(1), list, VM_PROPERTY_DEFAULT);
	if (status == 0)
		*result = vm_value_cell(&vm_object_now(vm_object_of(array))->cell);

unpinned:
	status = vm_pin_return(realm->heap, mark, status);
	wb_vector_release(&types);

	/* Succeeded, or the error of the reading. */
	return status;
}

/*
 * paletteRule(prelude, body): parses an @font-palette-values rule into [name, families' text, base-palette's text,
 * [entry, color's text, ...]], or returns null when the rule is invalid.
 */
static int
prelude_palette_rule(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct css_palette_rule rule;
	struct wb_arena arena;
	struct wb_units prelude;
	struct wb_units body;
	struct wb_units text;
	struct vm_string *string;
	vm_value array;
	vm_value colors;
	vm_value item;
	uint16_t unit;
	char number[16];
	size_t mark;
	size_t index;
	size_t at;
	size_t end;
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	wb_units_init(&prelude);
	wb_units_init(&body);
	wb_units_init(&text);
	wb_arena_init(&arena, 1024U);

	/* The two texts, read by the engine's grammar. */
	status = vm_to_string(realm, js_argument(args, count, 0), &string);
	if (status == 0)
		status = vm_string_append_units(string, &prelude);
	if (status == 0)
		status = vm_to_string(realm, js_argument(args, count, 1), &string);
	if (status == 0)
		status = vm_string_append_units(string, &body);
	valid = 0;
	if (status == 0)
		status = css_palette_rule_parse(realm->heap, &arena, prelude.data, prelude.length, body.data, body.length, &rule, &valid);
	if (status != 0 || !valid)
		goto released;

	/* Builds the answer with what it is made of rooted. */
	mark = vm_pin_enter(realm->heap);
	array = VM_VALUE_UNDEFINED;
	colors = VM_VALUE_UNDEFINED;
	item = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &colors);
	vm_pin_local(realm->heap, &item);
	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto unpinned;
	}
	colors = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (colors == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto unpinned;
	}
	status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(3), colors, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto unpinned;

	/* The name, the families and the base palette. */
	for (at = 0; at < rule.name->length && status == 0; at++) {
		unit = vm_string_at(rule.name, at);
		status = wb_units_append(&text, &unit, 1U);
	}
	if (status == 0)
		status = prelude_palette_put(realm, &array, &item, 0U, text.data, text.length);
	text.length = 0;
	for (index = 0; index < rule.family_count && status == 0; index++) {
		if (index != 0)
			status = wb_utf8_to_units((const unsigned char *)", ", 2U, &text);
		if (status == 0)
			status = css_palette_family_write(rule.families[index], &text);
	}
	if (status == 0)
		status = prelude_palette_put(realm, &array, &item, 1U, text.data, text.length);
	text.length = 0;
	number[0] = '\0';
	if (rule.base == CSS_FONT_PALETTE_LIGHT)
		snprintf(number, sizeof(number), "light");
	else if (rule.base == CSS_FONT_PALETTE_DARK)
		snprintf(number, sizeof(number), "dark");
	else if (rule.base == CSS_FONT_PALETTE_NAMED)
		snprintf(number, sizeof(number), "%u", (unsigned)rule.base_index);
	if (status == 0)
		status = wb_utf8_to_units((const unsigned char *)number, strlen(number), &text);
	if (status == 0)
		status = prelude_palette_put(realm, &array, &item, 2U, text.data, text.length);

	/* The colours: each entry's number, then its colour as the body writes it. */
	for (index = 0; index < rule.color_count && status == 0; index++) {
		status = vm_object_define(realm->heap, vm_object_of(colors), vm_value_int32((int32_t)(index * 2U)),
		    vm_value_int32((int32_t)rule.colors[index].entry), VM_PROPERTY_DEFAULT);
		end = rule.colors[index].end;
		if (end > body.length)
			end = body.length;
		if (status == 0)
			status = prelude_palette_put(realm, &colors, &item, (uint32_t)(index * 2U + 1U), body.data + rule.colors[index].start, end - rule.colors[index].start);
	}
	if (status == 0)
		*result = vm_value_cell(&vm_object_now(vm_object_of(array))->cell);

unpinned:
	status = vm_pin_return(realm->heap, mark, status);

released:
	wb_arena_release(&arena);
	wb_units_release(&prelude);
	wb_units_release(&body);
	wb_units_release(&text);

	/* Succeeded, or the error of the reading. */
	return status;
}

/* Puts a string of units at an index of an array the caller has pinned, through item, which it has pinned too. */
static int
prelude_palette_put(
	struct vm_realm *realm,
	vm_value *array,
	vm_value *item,
	uint32_t index,
	const uint16_t *units,
	size_t length)
{
	struct vm_string *string;
	int status;

	string = vm_string_from_units(realm->heap, units, length);
	if (string == NULL)
		return ENOMEM;
	*item = vm_value_cell(&string->cell);
	status = vm_object_define(realm->heap, vm_object_of(*array), vm_value_int32((int32_t)index), *item, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the string is in the array. */
	return 0;
}

/*
 * registerProperty(name, syntax, inherits, initial): registers a custom property for the window's cascade (initial undefined:
 * none); false when the registration is not valid (an initial value its syntax does not take, or one that is not
 * computationally independent).  The caller has checked the rest, and that the name is not registered yet.
 */
static int
prelude_register_property(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const uint16_t none[1];
	struct prelude_property_url_context url_context;
	struct bind_window *window;
	struct vm_string *string;
	struct css_sheet *sheet;
	struct wb_units name;
	struct wb_units syntax;
	struct wb_units initial;
	vm_value value;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(0);
	window = bind_window_of(realm);
	wb_units_init(&name);
	wb_units_init(&syntax);
	wb_units_init(&initial);
	status = vm_to_string(realm, js_argument(args, count, 0), &string);
	if (status == 0)
		status = vm_string_append_units(string, &name);
	if (status == 0)
		status = vm_to_string(realm, js_argument(args, count, 1), &string);
	if (status == 0)
		status = vm_string_append_units(string, &syntax);
	value = js_argument(args, count, 3);
	present = value != VM_VALUE_UNDEFINED;
	if (status == 0 && present)
		status = vm_to_string(realm, value, &string);
	if (status == 0 && present)
		status = vm_string_append_units(string, &initial);
	sheet = NULL;
	if (status == 0)
		status = css_sheet_create_property(&sheet, realm->heap, name.data, name.length, syntax.data, syntax.length,
		    vm_to_boolean(js_argument(args, count, 2)), present ? (initial.data != NULL ? initial.data : none) : NULL,
		    initial.length);
	wb_units_release(&name);
	wb_units_release(&syntax);
	wb_units_release(&initial);
	if (status == EINVAL)
		return 0;
	if (status != 0)
		return status;

	/* Resolves relative <url> / <image> initial values against the document's base URL. */
	if (window->document != NULL) {
		memset(&url_context, 0, sizeof(url_context));
		url_context.heap = realm->heap;
		status = bind_reflection_base(window->document, &url_context.base);
		if (status == ENOMEM) {
			css_sheet_destroy(sheet);
			return ENOMEM;
		}
		if (status == 0) {
			status = css_sheet_resolve_urls(sheet, NULL, prelude_resolve_property_url, &url_context);
			net_url_release(&url_context.base);
			if (status != 0) {
				css_sheet_destroy(sheet);
				return status;
			}
		}
	}

	/* The window keeps the sheet; the document is styled again with it (its sheets are gathered anew). */
	status = wb_vector_push(&window->registered_sheets, &sheet);
	if (status != 0) {
		css_sheet_destroy(sheet);
		return ENOMEM;
	}
	if (window->document != NULL)
		dom_note_change(&window->document->node, DOM_CHANGE_SHEETS, NULL, NULL);
	*result = vm_value_boolean(1);
	return 0;
}

/* Parses the (font, text) arguments shared by fontsLoad and fontsMatching. */
static int
prelude_fonts_query(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	struct css_canvas_font **font_out,
	uint32_t **points_out,
	size_t *used_out,
	int *valid_out)
{
	struct vm_string *string;
	struct css_canvas_font *font;
	struct wb_units units;
	uint32_t *points;
	size_t used;
	size_t index;
	uint32_t code;
	int status;

	/* Initializes outputs to empty before reading arguments. */
	*font_out = NULL;
	*points_out = NULL;
	*used_out = 0U;
	*valid_out = 0;

	/* Reads the CSS font shorthand as a canvas font; an unparseable font leaves *valid_out zero. */
	status = bind_to_string(realm, js_argument(args, count, 1), &string);
	if (status != 0)
		return status;
	font = malloc(sizeof(*font));
	if (font == NULL)
		return ENOMEM;
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status == 0)
		status = css_canvas_font(units.data, units.length, 16.0f, 16.0f, font);
	wb_units_release(&units);
	if (status != 0) {
		free(font);
		if (status == ENOMEM)
			return ENOMEM;

		/* Reports an invalid font string without failing the call. */
		return 0;
	}

	/* Reads the sample text and decodes UTF-16 code units (including surrogate pairs) to code points. */
	status = bind_to_string(realm, js_argument(args, count, 2), &string);
	if (status != 0) {
		free(font);
		return status;
	}
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	points = NULL;
	if (status == 0 && units.length != 0U) {
		points = malloc(units.length * sizeof(*points));
		if (points == NULL)
			status = ENOMEM;
	}
	used = 0U;
	for (index = 0U; status == 0 && index < units.length; index++) {
		code = units.data[index];
		if (code >= 0xD800U && code <= 0xDBFFU && index + 1U < units.length &&
		    units.data[index + 1U] >= 0xDC00U && units.data[index + 1U] <= 0xDFFFU) {
			code = 0x10000U + ((code - 0xD800U) << 10) + (units.data[index + 1U] - 0xDC00U);
			index++;
		}
		points[used] = code;
		used++;
	}
	wb_units_release(&units);
	if (status != 0) {
		free(points);
		free(font);
		return status;
	}

	/* Succeeded: publishes the parsed font and decoded code points. */
	*font_out = font;
	*points_out = points;
	*used_out = used;
	*valid_out = 1;
	return 0;
}

/*
 * fontsLoad(document, font, text, start): where the web faces of the
 * document that a font names for a text are (-1: the font is not one, else
 * an enum bind_fonts_state); start fetches the faces not asked for yet.
 */
static int
prelude_fonts_load(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct css_canvas_font *font;
	uint32_t *points;
	size_t used;
	double start;
	int valid;
	int state;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Requires a document node and a host implementing fonts_load. */
	window = bind_window_of(realm);
	*result = vm_value_number(0.0);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT || window->host.fonts_load == NULL)
		return 0;

	/* Reads the start flag before parsing the font and text arguments. */
	status = vm_to_number(realm, js_argument(args, count, 3), &start);
	if (status != 0)
		return status;

	/* Parses the CSS font shorthand and text code points. */
	status = prelude_fonts_query(realm, args, count, &font, &points, &used, &valid);
	if (status != 0)
		return status;
	if (!valid) {
		*result = vm_value_number(-1.0);
		return 0;
	}

	/* Re-reads the document pointer after argument conversions that may collect. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT) {
		free(points);
		free(font);
		return 0;
	}

	/* Queries where the matching faces stand and releases the parsed query buffers. */
	state = BIND_FONTS_IN;
	status = window->host.fonts_load(window->host.context, (struct dom_document *)node, font, points, used, start != 0.0, &state);
	free(points);
	free(font);
	if (status != 0)
		return status;

	/* Succeeded: reports the enum bind_fonts_state value. */
	*result = vm_value_number((double)state);
	return 0;
}

/*
 * fontsDeclare(document, cssText, quiet): declares for the document the web
 * face of one @font-face rule a script made (quiet: no page text names it).
 * A face made from bytes gives them too, and the number of its first declaration
 * for the document (0: none), as fontsDeclare(document, cssText, quiet, bytes, first).
 * The number that drops it again, or 0 when the text names no face to fetch.
 */
static int
prelude_fonts_declare(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct vm_string *string;
	struct bind_font_file file;
	const struct bind_font_file *given;
	unsigned char *bytes;
	int found;
	struct wb_units units;
	uint32_t id;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = vm_value_number(0.0);

	/* A document, and a host that keeps its faces. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT || window->host.fonts_declare == NULL)
		return 0;

	/* The rule's text. */
	status = bind_to_string(realm, js_argument(args, count, 1), &string);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);

	/* The bytes of a face made from a buffer (nothing below moves or frees them), and the number of its first declaration. */
	given = NULL;
	if (status == 0 && count > 3U) {
		found = js_typed_bytes(args[3], &bytes, &file.length);
		if (found) {
			file.bytes = bytes;
			file.first = (uint32_t)vm_value_as_number(js_argument(args, count, 4));
			given = &file;
		}
	}

	/* The face, declared for the document. */
	id = 0U;
	if (status == 0)
		status = window->host.fonts_declare(window->host.context, (struct dom_document *)node, units.data, units.length, js_argument(args, count, 2) == VM_VALUE_TRUE, given, &id);
	wb_units_release(&units);

	/* A text that names no face to fetch is told by the number 0. */
	if (status == EINVAL)
		return 0;
	if (status != 0)
		return status;
	*result = vm_value_number((double)id);

	/* Succeeded: the face's number. */
	return 0;
}

/* fontsState(document, id, start): where the face of the document with a number is (0: any face of it), an enum bind_fonts_state; start begins fetching an idle sheet face. */
static int
prelude_fonts_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	vm_value start_arg;
	double id;
	double start;
	int state;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = vm_value_number((double)BIND_FONTS_UNASKED);

	/* A document and a face's number. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT)
		return 0;
	status = vm_to_number(realm, js_argument(args, count, 1), &id);
	if (status != 0)
		return status;

	/* Reads the optional start flag (0 when omitted or undefined). */
	start = 0.0;
	start_arg = js_argument(args, count, 2);
	if (start_arg != VM_VALUE_UNDEFINED) {
		status = vm_to_number(realm, start_arg, &start);
		if (status != 0)
			return status;
	}

	/* A window with no host keeps no faces: none of the document is on its way. */
	if (window->host.fonts_state == NULL) {
		if (id == 0.0)
			*result = vm_value_number((double)BIND_FONTS_IN);
		return 0;
	}

	/* Only a number a face can have, or 0 for every face. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node != NULL && node->type == DOM_DOCUMENT && id >= 0.0 && id <= 4294967295.0) {
		state = window->host.fonts_state(window->host.context, (struct dom_document *)node, (uint32_t)id, start != 0.0);
		*result = vm_value_number((double)state);
	}

	/* Succeeded: where the face is. */
	return 0;
}

/* fontsList(document): flat array [id, state, id, state, ...] of active sheet faces in cascade order. */
static int
prelude_fonts_list(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct wb_vector faces;
	const struct bind_font_place *items;
	vm_value small[128];
	vm_value *parts;
	size_t index;
	size_t max_count;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Returns an empty array when no document or host callback is available. */
	window = bind_window_of(realm);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT || window->host.fonts_list == NULL) {
		status = js_builtin_array(realm, NULL, 0U, result);
		if (status != 0)
			return status;

		/* Succeeded: empty list. */
		return 0;
	}

	/* Queries the active sheet faces of the document. */
	wb_vector_init(&faces, sizeof(struct bind_font_place));
	status = window->host.fonts_list(window->host.context, (struct dom_document *)node, &faces);
	if (status != 0) {
		wb_vector_release(&faces);
		return status;
	}

	/* Rejects lists whose flattened size would overflow allocation or JS array length limits. */
	max_count = SIZE_MAX / 2U / sizeof(*parts);
	if (faces.count > max_count || faces.count > (size_t)(UINT32_MAX / 2U)) {
		wb_vector_release(&faces);
		return ENOMEM;
	}

	/* Packs [id, state] number pairs using the stack buffer when small (numbers are not GC cells). */
	parts = small;
	if (faces.count > sizeof(small) / sizeof(small[0]) / 2U) {
		parts = malloc(faces.count * 2U * sizeof(*parts));
		if (parts == NULL) {
			wb_vector_release(&faces);
			return ENOMEM;
		}
	}
	items = faces.items;
	for (index = 0U; index < faces.count; index++) {
		parts[index * 2U] = vm_value_number((double)items[index].id);
		parts[index * 2U + 1U] = vm_value_number((double)items[index].state);
	}

	/* Builds the flat JS array and releases the temporary C buffers. */
	status = js_builtin_array(realm, parts, (uint32_t)(faces.count * 2U), result);
	if (parts != small)
		free(parts);
	wb_vector_release(&faces);
	if (status != 0)
		return status;

	/* Succeeded: flat [id, state, ...] array returned. */
	return 0;
}

/* fontsDescribe(document, id): [descriptors, sources, family] strings for a sheet face id, or null when absent. */
static int
prelude_fonts_describe(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct wb_units family;
	struct wb_units descriptors;
	struct wb_units sources;
	vm_value parts[3];
	double id;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Defaults to null when the face cannot be described. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT || window->host.fonts_describe == NULL)
		return 0;

	/* Pins the three string elements across string and array allocations that may trigger GC. */
	parts[0] = VM_VALUE_UNDEFINED;
	parts[1] = VM_VALUE_UNDEFINED;
	parts[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 3U);

	/* Reads the sheet face identifier before resolving the document pointer across GC. */
	status = vm_to_number(realm, js_argument(args, count, 1), &id);
	if (status != 0)
		return status;
	if (!(id >= 1.0 && id <= 4294967295.0))
		return 0;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT)
		return 0;

	/* Fetches the family, non-src descriptors, and resolved CSS src list from the host. */
	wb_units_init(&family);
	wb_units_init(&descriptors);
	wb_units_init(&sources);
	status = window->host.fonts_describe(window->host.context,
					     (struct dom_document *)node,
					     (uint32_t)id,
					     &family,
					     &descriptors,
					     &sources);
	if (status == ENOENT) {
		wb_units_release(&sources);
		wb_units_release(&descriptors);
		wb_units_release(&family);
		return 0;
	}
	if (status != 0) {
		wb_units_release(&sources);
		wb_units_release(&descriptors);
		wb_units_release(&family);
		return status;
	}

	/* Converts the three UTF-16 buffers into pinned JS strings. */
	status = bind_units(realm, descriptors.data, descriptors.length, &parts[0]);
	if (status == 0)
		status = bind_units(realm, sources.data, sources.length, &parts[1]);
	if (status == 0)
		status = bind_units(realm, family.data, family.length, &parts[2]);

	/* Releases the temporary UTF-16 buffers before constructing the result array. */
	wb_units_release(&sources);
	wb_units_release(&descriptors);
	wb_units_release(&family);
	if (status != 0)
		return status;

	/* Constructs the [descriptors, sources, family] array. */
	status = js_builtin_array(realm, parts, 3U, result);
	if (status != 0)
		return status;

	/* Succeeded: sheet face description returned. */
	return 0;
}

/* fontsMatching(document, font, text): array of matching active non-quiet face ids. */
static int
prelude_fonts_matching(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct css_canvas_font *font;
	struct wb_vector ids;
	const uint32_t *items;
	uint32_t *points;
	vm_value small[64];
	vm_value *parts;
	size_t used;
	size_t index;
	size_t max_count;
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Returns an empty array when no document or host callback is available. */
	window = bind_window_of(realm);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT || window->host.fonts_matching == NULL) {
		status = js_builtin_array(realm, NULL, 0U, result);
		if (status != 0)
			return status;

		/* Succeeded: empty match list. */
		return 0;
	}

	/* Parses the CSS font shorthand and text code points. */
	status = prelude_fonts_query(realm, args, count, &font, &points, &used, &valid);
	if (status != 0)
		return status;
	if (!valid) {
		status = js_builtin_array(realm, NULL, 0U, result);
		if (status != 0)
			return status;

		/* Succeeded: unparseable font matches nothing. */
		return 0;
	}

	/* Re-reads the document pointer after argument conversions that may collect. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT) {
		free(points);
		free(font);
		status = js_builtin_array(realm, NULL, 0U, result);
		if (status != 0)
			return status;
		return 0;
	}

	/* Collects matching face identifiers from the host. */
	wb_vector_init(&ids, sizeof(uint32_t));
	status = window->host.fonts_matching(window->host.context, (struct dom_document *)node, font, points, used, &ids);
	free(points);
	free(font);
	if (status != 0) {
		wb_vector_release(&ids);
		return status;
	}

	/* Guards against allocation or array length overflow. */
	max_count = SIZE_MAX / sizeof(*parts);
	if (ids.count > max_count || ids.count > (size_t)UINT32_MAX) {
		wb_vector_release(&ids);
		return ENOMEM;
	}

	/* Packs numeric identifiers using the stack buffer when small (numbers are not GC cells). */
	parts = small;
	if (ids.count > sizeof(small) / sizeof(small[0])) {
		parts = malloc(ids.count * sizeof(*parts));
		if (parts == NULL) {
			wb_vector_release(&ids);
			return ENOMEM;
		}
	}
	items = ids.items;
	for (index = 0U; index < ids.count; index++)
		parts[index] = vm_value_number((double)items[index]);

	/* Constructs the JS array and releases temporary C buffers. */
	status = js_builtin_array(realm, parts, (uint32_t)ids.count, result);
	if (parts != small)
		free(parts);
	wb_vector_release(&ids);
	if (status != 0)
		return status;

	/* Succeeded: matching face identifiers returned. */
	return 0;
}

/*
 * fontsWatch(document, started): keeps the function the document's set is
 * told with when a face of it begins to be fetched (started left out: keeps
 * the one it has), and gives how many faces of the document's sheets failed.
 */
static int
prelude_fonts_watch(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_document *document;
	vm_value started;
	int failed;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = vm_value_number(0.0);

	/* A document, and a host that keeps its faces. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT || window->host.fonts_watch == NULL)
		return 0;
	document = (struct dom_document *)node;

	/* The function to tell, kept by the document (its trace marks it) and gone with it. */
	started = js_argument(args, count, 1);
	if (vm_value_is_callable(started))
		document->font_started = vm_value_as_cell(started);

	/* The host watches the fetches from now on. */
	failed = window->host.fonts_watch(window->host.context, document);
	*result = vm_value_number((double)failed);

	/* Succeeded: the set is watched. */
	return 0;
}

/* fontsDrop(document, id): takes away the face of the document a script declared with a number. */
static int
prelude_fonts_drop(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	double id;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;

	/* A document, and a host that keeps its faces. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT || window->host.fonts_drop == NULL)
		return 0;

	/* The number, taken away. */
	status = vm_to_number(realm, js_argument(args, count, 1), &id);
	if (status != 0)
		return status;

	/* Only a number a face can have. */
	if (id >= 1.0 && id <= 4294967295.0)
		window->host.fonts_drop(window->host.context, (struct dom_document *)node, (uint32_t)id);

	/* Succeeded: the face is gone. */
	return 0;
}

/* ruleInfo(sheet, index): the rule of a sheet as "id type source", or undefined. */
static int
prelude_rule_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 2U)
		return 0;
	return vm_native_run(realm, bind_cssom_rule_info, args[0], args + 1, count - 1U, result);
}

/* sheetMedia(sheet): the media text of a sheet; sheetMediaSet(sheet, text) sets it. */
static int
prelude_sheet_media(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 1U)
		return 0;
	return vm_native_run(realm, bind_cssom_media_text, args[0], args + 1, count - 1U, result);
}

static int
prelude_sheet_media_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 2U)
		return 0;
	return vm_native_run(realm, bind_cssom_media_set, args[0], args + 1, count - 1U, result);
}

/* ruleReplace(sheet, index, text): replaces a rule of a sheet and gives its new identity. */
static int
prelude_rule_replace(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 3U)
		return 0;
	return vm_native_run(realm, bind_cssom_rule_replace, args[0], args + 1, count - 1U, result);
}

/* importSheet(sheet, id): the sheet of an @import rule of a sheet, or null. */
static int
prelude_import_sheet(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 2U)
		return 0;
	return vm_native_run(realm, bind_cssom_import_sheet, args[0], args + 1, count - 1U, result);
}

/* importRewrite(sheet, id, text): writes a changed @import rule back and tells whether it was taken. */
static int
prelude_import_rewrite(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	if (count < 3U)
		return 0;
	return vm_native_run(realm, bind_cssom_import_rewrite, args[0], args + 1, count - 1U, result);
}

/*
 * setPopover(element, open, modal, source): whether the element is in the top layer, as a popover or as a modal dialog (the
 * page is styled again); source is the element that showed a popover (its button or showPopover's source), if one did.
 */
static int
prelude_set_popover(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *source;
	struct dom_element *element;
	int open;
	int order;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	open = js_argument(args, count, 1) == VM_VALUE_TRUE;
	if ((element->popover_open != 0) != (open != 0)) {
		/* What opens later is above. */
		order = 0;
		if (open) {
			order = prelude_top_layer_next();
			element->top_place = order;
		}
		element->popover_open = order;
		element->dialog_modal = open && js_argument(args, count, 2) == VM_VALUE_TRUE;
		if (element->dialog_modal != 0)
			node->document->modal_opened = 1;

		/* The element that showed it, which Tab's order puts it after until it closes. */
		source = NULL;
		if (open)
			source = bind_node_of(js_argument(args, count, 3));
		element->popover_invoker = NULL;
		if (source != NULL && source->type == DOM_ELEMENT) {
			element->popover_invoker = (struct dom_element *)source;
			dom_node_barrier(node, source);
			node->document->popover_invoked = 1;
		}
		dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
		if (open)
			prelude_top_layer_reveal(node);
	}
	UNUSED_PARAMETER(realm);
	return 0;
}

/*
 * setCustomState(element, built, form, bare): a custom element its constructor built (true) or whose upgrade failed or is
 * running (false); form says whether it is a form-associated one from now (true) or no longer (false), and leaves it
 * as it is when missing; bare (true) says that its definition disables shadow roots.
 */
static int
prelude_set_custom_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct bind_window *window;
	vm_value given;
	vm_value form;
	int built;
	int status;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	given = js_argument(args, count, 1);
	built = given == VM_VALUE_TRUE;
	dom_element_set_custom_state(element, built ? DOM_CUSTOM_BUILT : DOM_CUSTOM_FAILED);

	/* Its definition disables the shadow root the parser would attach to it. */
	if (js_argument(args, count, 3) == VM_VALUE_TRUE)
		node->flags |= DOM_NODE_CUSTOM_NO_SHADOW;

	/* It becomes a control of its form: the kept lists of controls are made again, and what reads that of it and of its form is styled again. */
	form = js_argument(args, count, 2);
	if (form == VM_VALUE_TRUE && (node->flags & DOM_NODE_FORM_CUSTOM) == 0U) {
		node->flags |= DOM_NODE_FORM_CUSTOM;
		node->document->listed_generation++;
		dom_note_change(node, DOM_CHANGE_STATE, NULL, NULL);
	}

	/* One that names its form makes a change of an id worth looking at. */
	window = bind_document_window(node->document);
	if (form == VM_VALUE_TRUE && window != NULL && dom_attribute_ascii(element, "form") != NULL)
		window->custom_form_ids = 1;

	/* It is one no longer: what it said of its validity is taken back while it still is one, and then the mark. */
	if (form == VM_VALUE_FALSE && (node->flags & DOM_NODE_FORM_CUSTOM) != 0U) {
		status = dom_control_set_internals(element, 0U);
		if (status != 0)
			return status;
		dom_note_change(node, DOM_CHANGE_STATE, NULL, NULL);
		node->flags &= ~DOM_NODE_FORM_CUSTOM;
		node->document->listed_generation++;
		dom_note_change(node, DOM_CHANGE_STATE, NULL, NULL);
	}
	return 0;
}

/* customForms(): a definition has form callbacks, so the window's form-associated custom elements are recorded when their forms change. */
static int
prelude_custom_forms(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window != NULL)
		window->custom_forms = 1;

	/* Succeeded: the window records its changes from now on. */
	return 0;
}

/*
 * setCustomStates(element, joined): the states of a custom element's CustomStateSet, joined with U+0000 before, between and
 * after them ("" for none); the page is styled again where :state() is read when they changed.
 */
static int
prelude_set_custom_states(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct vm_string *string;
	vm_value given;
	int same;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	given = js_argument(args, count, 1);
	if (node == NULL || node->type != DOM_ELEMENT || !vm_value_is_string(given))
		return 0;
	element = (struct dom_element *)node;
	status = bind_to_string(realm, given, &string);
	if (status != 0)
		return status;
	if (string->length == 0)
		string = NULL;

	/* The same states leave the style as it is. */
	same = string == NULL && element->custom_states == NULL;
	if (string != NULL && element->custom_states != NULL)
		same = vm_string_equal(string, element->custom_states);
	if (same)
		return 0;
	element->custom_states = string;
	if (string != NULL)
		dom_node_barrier(node, string);
	dom_note_change(node, DOM_CHANGE_STATE, NULL, NULL);

	/* Succeeded: the element has its new states. */
	return 0;
}

/* Finds the form-associated custom element an argument is, or NULL when it is none. */
static struct dom_element *
prelude_internals_element(
	const vm_value *args,
	unsigned count)
{
	struct dom_node *node;

	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT || (node->flags & DOM_NODE_FORM_CUSTOM) == 0U)
		return NULL;

	/* Succeeded: the element. */
	return (struct dom_element *)node;
}

/*
 * internalsFlags(element, flags): the validity flags (DOM_VALIDITY_*) a form-associated custom element gave itself,
 * -1 for another element; with flags, they are kept first.
 */
static int
prelude_internals_flags(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value given;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(-1);
	element = prelude_internals_element(args, count);
	if (element == NULL)
		return 0;

	/* The new flags, when some are given. */
	given = js_argument(args, count, 1);
	if (given != VM_VALUE_UNDEFINED) {
		status = vm_to_number(realm, given, &number);
		if (status != 0)
			return status;
		status = dom_control_set_internals(element, (unsigned)number);
		if (status != 0)
			return status;
	}

	/* Succeeded: the flags it holds now. */
	*result = vm_value_int32(element->control != NULL ? (int32_t)element->control->internals_flags : 0);
	return 0;
}

/* internalsForm(element): the form that owns a form-associated custom element, or null. */
static int
prelude_internals_form(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_element *form;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	element = prelude_internals_element(args, count);
	if (element == NULL)
		return 0;

	/* Its form's object, when it has one. */
	form = dom_form_owner(element);
	if (form == NULL)
		return 0;
	status = bind_wrap(bind_window_of(realm), &form->node, result);
	return status;
}

/* internalsShadow(element): an element's shadow root, a closed one too, or null. */
static int
prelude_internals_shadow(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *shadow;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* The root's object, when it has one. */
	shadow = ((struct dom_element *)node)->shadow_root;
	if (shadow == NULL)
		return 0;
	status = bind_wrap(bind_window_of(realm), shadow, result);
	return status;
}

/* internalsLabels(element): the labels of a form-associated custom element. */
static int
prelude_internals_labels(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	element = prelude_internals_element(args, count);
	if (element == NULL)
		return 0;

	/* The list kept with its state. */
	status = bind_element_labels(realm, &element->node, result);
	return status;
}

/* customAttributes(observer, names): the observer that hears of the changes of the names (null for all) on built custom elements. */
static int
prelude_custom_attributes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	return bind_mutation_custom(realm, js_argument(args, count, 0), js_argument(args, count, 1));
}

/*
 * Whether a custom element definition concerns an element: with a name, an HTML element of that local name no definition
 * has touched (one a definition of the name upgrades); without one, an element a definition has touched or an HTML
 * element of a valid custom element name.
 */
int
bind_custom_concerns(
	const struct dom_element *element,
	const struct vm_string *name)
{
	/* A definition only touches HTML elements of no known tag (read first: the state is far from the names). */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_UNKNOWN || element->local_name == NULL)
		return 0;
	if (element->custom_state != DOM_CUSTOM_NONE)
		return name == NULL;
	if (name != NULL)
		return vm_string_equal(element->local_name, name);
	return dom_custom_name(element->local_name);
}

/*
 * Adds the elements under root (and root, when an element) a definition concerns, in shadow-including tree order: a
 * shadow tree, closed ones too, right after its host and before the host's children.  Each shadow root met goes to
 * roots, when given, in the same order.  The shadow trees may be as deep as the page made them, so the walk goes on
 * from node to node and not by a call for each.
 */
static int
prelude_custom_walk(
	struct dom_node *root,
	const struct vm_string *name,
	struct wb_vector *elements,
	struct wb_vector *roots)
{
	struct dom_element *element;
	struct dom_node *node;
	int concerned;
	int status;

	/* Each node of the subtree, the root first. */
	for (node = root; node != NULL; node = dom_shadow_following(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;

		/* An element the definition concerns. */
		element = (struct dom_element *)node;
		concerned = bind_custom_concerns(element, name);
		if (concerned) {
			status = wb_vector_push(elements, &node);
			if (status != 0)
				return status;
		}

		/* Its shadow root, which the walk goes into next. */
		if (element->shadow_root != NULL && roots != NULL) {
			status = wb_vector_push(roots, &element->shadow_root);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: every element and shadow root is listed. */
	return 0;
}

/*
 * customTree(root, name, roots): the elements a definition concerns (bind_custom_concerns; name is a string or null)
 * among root and its shadow-including descendants, in shadow-including tree order, in a new array; without a call for
 * each element.  When roots is an array, the shadow roots met are pushed to it.
 */
static int
prelude_custom_tree(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *root;
	struct dom_node **items;
	struct vm_string *name;
	vm_value array;
	vm_value roots_array;
	struct wb_vector found;
	struct wb_vector roots;
	vm_value argument;
	size_t index;
	struct vm_object *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &roots_array);

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	*result = array;
	root = bind_node_of(js_argument(args, count, 0));
	if (root == NULL)
		return 0;
	argument = js_argument(args, count, 1);
	name = vm_value_is_string(argument) ? (struct vm_string *)vm_value_as_cell(argument) : NULL;
	argument = js_argument(args, count, 2);
	roots_array = VM_VALUE_EMPTY;
	if (vm_value_is_object(argument))
		roots_array = argument;

	/* Nothing to find for a name no element of the document waits for, when no shadow root is asked for or can be met. */
	if (name != NULL && !dom_custom_waiting(root->document, name) && (roots_array == VM_VALUE_EMPTY || !root->document->shadow_attached))
		return 0;

	/* The nodes first, before any wrapper is made (no script runs while they are found). */
	wb_vector_init(&found, sizeof(struct dom_node *));
	wb_vector_init(&roots, sizeof(struct dom_node *));
	status = prelude_custom_walk(root, name, &found, roots_array != VM_VALUE_EMPTY ? &roots : NULL);

	/* Their objects. */
	items = found.items;
	for (index = 0; status == 0 && index < found.count; index++)
		status = bind_array_push_node(window, vm_object_of(array), items[index]);
	items = roots.items;
	for (index = 0; status == 0 && index < roots.count; index++)
		status = bind_array_push_node(window, vm_object_of(roots_array), items[index]);
	wb_vector_release(&found);
	wb_vector_release(&roots);
	return status;
}

/*
 * javascriptURLAllowed(url): whether the document's policies let the script of a javascript: URL (the whole URL,
 * percent-decoded, which their hashes are of) run, reporting it when they do not.
 */
static int
prelude_javascript_url_allowed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_units text;
	int allowed;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_TRUE;
	window = bind_window_of(realm);
	if (window->csp_count == 0)
		return 0;

	/* The URL's text, asked of the document's policies. */
	wb_units_init(&text);
	status = prelude_form_units(realm, js_argument(args, count, 0), &text);
	allowed = 1;
	if (status == 0)
		status = bind_javascript_url_allowed(window, text.data, text.length, &allowed);
	wb_units_release(&text);
	if (status != 0)
		return status;
	*result = vm_value_boolean(allowed);
	return 0;
}

/* Tells whether the window's policies let a javascript: URL's script (the whole decoded URL) run, reporting it when not. */
int
bind_javascript_url_allowed(
	struct bind_window *window,
	const uint16_t *text,
	size_t length,
	int *allowed)
{
	struct bind_csp_request request;
	int status;

	*allowed = 1;
	if (window->csp_count == 0)
		return 0;

	/* The URL's script is inline code, which a policy's nonce does not let in. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_JAVASCRIPT_URL;
	request.text = text;
	request.text_length = length;
	status = bind_csp_check(window, &request, allowed, NULL);
	return status;
}

/*
 * javascriptURLRun(source): runs the script of a javascript: URL the policies let in, as an inline script of the
 * document (it is no string made into code: eval's permission is not asked for).  Its errors are reported here.
 * When a framed window's script ends with a string and the same document still stands, the string replaces that
 * frame's document; that of a top-level window is returned, for the caller to write in place of its document.
 */
static int
prelude_javascript_url_run(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_document *before_document;
	struct vm_cell *root;
	struct wb_units source;
	struct wb_units made;
	struct vm_string *text;
	int string;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->detached || window->document == NULL)
		return 0;

	/* Pins the current document across script execution so we only replace if it did not change. */
	before_document = window->document;
	root = &before_document->node.cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Runs the script, and keeps the string it ends with when a document can be made of it. */
	wb_units_init(&source);
	wb_units_init(&made);
	string = 0;
	status = prelude_form_units(realm, js_argument(args, count, 0), &source);
	if (status == 0) {
		if (window->frame == NULL || window->host.frame_made != NULL)
			status = bind_javascript_url_run(window, source.data, source.length, &made, &string);
		else
			status = bind_javascript_url_run(window, source.data, source.length, NULL, NULL);
	}
	wb_units_release(&source);

	/* Replaces the frame's document when a string was returned and the same window and document remain active. */
	before_document = (struct dom_document *)root;
	if (status == 0 && string &&
	    !window->detached &&
	    window->frame != NULL &&
	    window->document == before_document &&
	    bind_frame_child(&window->frame->node) == window &&
	    window->host.frame_made != NULL)
		status = window->host.frame_made(window->host.context, window, made.data, made.length);
	else if (status == 0 && string && !window->detached && window->frame == NULL && window->document == before_document) {
		text = vm_string_from_units(realm->heap, made.data, made.length);
		status = text == NULL ? ENOMEM : 0;
		if (text != NULL)
			*result = vm_value_cell(text);
	}
	wb_units_release(&made);
	vm_heap_remove_root(realm->heap, &root);

	/* The script was stopped, or memory ran out. */
	if (status != 0)
		return status;

	/* Succeeded: the script ran, or its error was reported. */
	return 0;
}

/*
 * Runs a javascript: URL's decoded script in the window, after the window's
 * Trusted Types have judged it when it requires trusted values: what they give
 * is what runs, and what they refuse does not.  When made is given and the
 * script ends with a string, it is appended to made and *string is set.
 */
int
bind_javascript_url_run(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	struct wb_units *made,
	int *string)
{
	struct wb_buffer location;
	struct wb_units judged;
	int sandboxed;
	int allowed;
	int status;

	/* A window that requires trusted values judges the script, unless its sandbox runs none anyway. */
	wb_units_init(&judged);
	sandboxed = window->sandbox & BIND_SANDBOX_SCRIPTS;
	if (window->trusted_required && sandboxed == 0) {
		status = bind_trusted_url_script(window, source, length, &judged, &allowed);
		if (status != 0 || !allowed) {
			wb_units_release(&judged);
			return status;
		}

		/* The default policy's script may have taken the window away. */
		if (window->detached || window->document == NULL) {
			wb_units_release(&judged);
			return 0;
		}
		source = judged.data;
		length = judged.length;
	}

	/* The document's URL names the script in its errors. */
	wb_buffer_init(&location);
	status = bind_document_url(window->document, 0, &location);
	if (status == 0)
		status = bind_run_script_made(window, source, length, wb_buffer_string(&location), made, string);
	wb_buffer_release(&location);
	wb_units_release(&judged);
	return status;
}

/*
 * Runs the script of a javascript: URL one window has another navigate to.
 * Both windows must be live and of one origin, and the policies of both must
 * let the script in; *ran says whether the navigation went through, and made
 * and *string are as bind_javascript_url_run's.
 */
int
bind_window_javascript_url(
	struct bind_window *source,
	struct bind_window *target,
	const char *url,
	struct wb_units *made,
	int *string,
	int *ran)
{
	static const char prefix[] = "javascript:";
	struct wb_buffer decoded;
	struct wb_units text;
	const char *colon;
	uint32_t code_point;
	size_t index;
	int allowed;
	int error;

	*string = 0;
	*ran = 0;
	colon = strchr(url, ':');
	if (colon == NULL || !prelude_javascript_url_reaches(source, target))
		return 0;

	/* One text, the URL decoded, is what the policies are asked about and what runs. */
	wb_buffer_init(&decoded);
	wb_units_init(&text);
	error = net_percent_decode(colon + 1, strlen(colon + 1), &decoded);
	for (index = 0; error == 0 && index < sizeof(prefix) - 1U; index++)
		error = wb_units_append_code_point(&text, (uint32_t)prefix[index]);
	for (index = 0; error == 0 && index < decoded.length; ) {
		index += wb_utf8_decode(decoded.data + index, decoded.length - index, &code_point);
		error = wb_units_append_code_point(&text, code_point);
	}
	wb_buffer_release(&decoded);

	/* The policies of the window that asks, then those of the window it asks in. */
	allowed = 1;
	if (error == 0)
		error = bind_javascript_url_allowed(source, text.data, text.length, &allowed);
	if (error == 0 && allowed)
		error = bind_javascript_url_allowed(target, text.data, text.length, &allowed);

	/* The windows are asked again, as they were asked before the policies were. */
	if (error == 0 && allowed && prelude_javascript_url_reaches(source, target)) {
		*ran = 1;
		error = bind_javascript_url_run(target, text.data + sizeof(prefix) - 1U, text.length - (sizeof(prefix) - 1U), made, string);
	}
	wb_units_release(&text);
	return error;
}

/* Tells whether both windows are live and the first may reach the second's objects. */
static int
prelude_javascript_url_reaches(
	struct bind_window *source,
	struct bind_window *target)
{
	if (source->detached || source->document == NULL || target->detached || target->document == NULL)
		return 0;
	return bind_window_reachable(source, target);
}

/* Tells whether a URL, as it is serialized, is a javascript: one. */
static int
prelude_javascript_url_text(
	const struct vm_string *url)
{
	static const char scheme[] = "javascript:";
	size_t index;

	if (url->length < sizeof(scheme) - 1U)
		return 0;
	for (index = 0; index < sizeof(scheme) - 1U; index++) {
		if (vm_string_at(url, index) != (uint16_t)scheme[index])
			return 0;
	}
	return 1;
}

/*
 * focus(element, how): asks the page that keeps the window's focus to focus
 * an element (how: 1 as the page decides the ring, 2 shown, 3 not shown) or
 * to take the focus from it (0).  Returns true when the page keeps the
 * focus (whether it moved or not), false when the window's scripts keep it.
 */
static int
prelude_focus(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *home;
	struct dom_node *node;
	double how;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window whose page keeps no focus leaves it to its scripts. */
	window = bind_window_of(realm);
	*result = VM_VALUE_FALSE;
	if (window->host.focus == NULL)
		return 0;
	*result = VM_VALUE_TRUE;

	/* Only an element of a window's document (this one's, or another's this script reaches) is asked of that window's page. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	home = node->document->view;
	if (home == NULL || home->detached || home->document != node->document || home->host.focus == NULL)
		return 0;
	status = vm_to_number(realm, js_argument(args, count, 1), &how);
	if (status != 0)
		return status;

	/* The page moves the focus and runs the events. */
	status = home->host.focus(home->host.context, (struct dom_element *)node, (int)how);
	if (status != 0)
		return status;

	/* Succeeded: the page has done what was asked. */
	return 0;
}

/*
 * hasFocus(document): whether a document, or one of a frame in it, has the
 * focus of the program's window (what a clipboard write asks too); a document
 * no window shows has not.
 */
static int
prelude_has_focus(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *home;
	struct dom_node *node;
	int focused;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The window that shows the document now. */
	*result = VM_VALUE_FALSE;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_DOCUMENT)
		return 0;
	home = node->document->view;
	if (home == NULL || home->detached || home->document != node->document || home->host.clipboard == NULL)
		return 0;

	/* Succeeded: the page knows where the focus is. */
	focused = home->host.clipboard->focused(home->host.context, home);
	*result = vm_value_boolean(focused);
	return 0;
}

/*
 * focused([deep]): the element that has the window's focus, null when none
 * does, or undefined when the window's scripts keep the focus themselves.  One
 * in a shadow tree is told as its host, as scripts see it, unless deep is true.
 */
static int
prelude_focused(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *node;
	int deep;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window whose page keeps no focus. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (window->host.focused == NULL)
		return 0;

	/* The page's focused element, or nothing. */
	*result = VM_VALUE_NULL;
	element = window->host.focused(window->host.context, window->document);
	if (element == NULL)
		return 0;

	/* The element itself, or what the document sees of it. */
	deep = 0;
	if (count > 0)
		deep = vm_to_boolean(args[0]);
	node = &element->node;
	if (!deep)
		node = dom_retarget(node, &window->document->node);
	status = bind_wrap(window, node, result);
	if (status != 0)
		return status;

	/* Succeeded: the element. */
	return 0;
}

/* nodeRect(node): where a node's boxes are in the viewport as [x, y, width, height], or null without a box. */
static int
prelude_node_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	vm_value array;
	struct bind_box box;
	double scroll_x;
	double scroll_y;
	double part[4];
	int index;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a node of this window's document laid out by the host has a place. */
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || window->host.node_box == NULL)
		return 0;
	memset(&box, 0, sizeof(box));
	if (!window->host.node_box(window->host.context, node, &box))
		return 0;

	/* The page's place less the scroll. */
	scroll_x = 0.0;
	scroll_y = 0.0;
	bind_window_scroll(window, &scroll_x, &scroll_y);
	part[0] = box.x - scroll_x;
	part[1] = box.y - scroll_y;
	part[2] = box.width;
	part[3] = box.height;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* Succeeded: the four numbers. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	for (index = 0; index < 4; index++) {
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(index), vm_value_number(part[index]), VM_PROPERTY_DEFAULT);
		if (status != 0)
			return status;
	}
	*result = array;
	return 0;
}

/*
 * paintCandidates(largest): the text and the pictures the page paints that are larger than largest, from the boxes the
 * layout made.  A flat array: first 1 when a background picture is still on its way and 0 otherwise, then for each
 * candidate its element, its kind (0 text of the element's block, 1 an <img>, 2 a background picture), its area
 * (a picture's scaled down to its natural size) and the URL a background picture names (null for the others); or
 * null when the page cannot say (the window is a frame's).
 */
static int
prelude_paint_candidates(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_paint_candidate *items;
	vm_value array;
	struct wb_vector list;
	double scroll_x;
	double scroll_y;
	double largest;
	size_t index;
	int waiting;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a window whose page lays its own document out can say. */
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	if (window->host.paint_candidates == NULL)
		return 0;
	status = vm_to_number(realm, js_argument(args, count, 0), &largest);
	if (status != 0)
		return status;
	status = bind_frame_viewport(window);
	if (status != 0)
		return status;

	/* The page's list, under the scroll. */
	scroll_x = 0.0;
	scroll_y = 0.0;
	bind_window_scroll(window, &scroll_x, &scroll_y);
	wb_vector_init(&list, sizeof(struct bind_paint_candidate));
	waiting = 0;
	status = window->host.paint_candidates(window->host.context, window->document, scroll_x, scroll_y,
	    (double)window->viewport_width, (double)window->viewport_height, largest, &list, &waiting);
	if (status < 0) {
		wb_vector_release(&list);
		return 0;
	}
	if (status != 0) {
		wb_vector_release(&list);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* The flat array; the elements' wrappers are made while the array is held. */
	status = bind_array_create(realm, &made);
	if (status == 0)
		array = vm_value_cell(made);
	if (status == 0)
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(0), vm_value_int32(waiting), VM_PROPERTY_DEFAULT);
	items = list.items;
	for (index = 0; status == 0 && index < list.count; index++) {
		if (items[index].kind == BIND_PAINT_NONE)
			continue;
		status = bind_array_push_node(window, vm_object_of(array), items[index].node);
		if (status == 0)
			status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)vm_object_now(vm_object_of(array))->length), vm_value_int32(items[index].kind), VM_PROPERTY_DEFAULT);
		if (status == 0)
			status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)vm_object_now(vm_object_of(array))->length), vm_value_number(items[index].size), VM_PROPERTY_DEFAULT);
		if (status == 0)
			status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)vm_object_now(vm_object_of(array))->length),
			    items[index].url != NULL ? vm_value_cell(items[index].url) : VM_VALUE_NULL, VM_PROPERTY_DEFAULT);
	}
	wb_vector_release(&list);
	if (status != 0)
		return status;

	/* Succeeded: the candidates. */
	*result = array;
	return 0;
}

/*
 * paintUnchanged(): reports true when the window's document, stylesheets,
 * frame images, scroll position, and viewport size have not changed since
 * first-contentful-paint was recorded.
 */
static int
prelude_paint_unchanged(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t sheets;
	double scroll_x;
	double scroll_y;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Requires an attached document with a recorded FCP timestamp. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(0);
	if (window == NULL || window->detached || !window->paint_recorded || window->document == NULL)
		return 0;

	/* Rejects any DOM, frame-image, stylesheet, scroll, or viewport change since FCP. */
	if (window->document->generation != window->paint_doc_generation)
		return 0;
	if (window->document->images_generation != window->paint_images_generation)
		return 0;
	sheets = 0U;
	if (window->host.sheets_generation != NULL)
		sheets = window->host.sheets_generation(window->host.context);
	if (sheets != window->paint_sheets_generation)
		return 0;
	scroll_x = 0.0;
	scroll_y = 0.0;
	bind_window_scroll(window, &scroll_x, &scroll_y);
	if (scroll_x != window->paint_scroll_x || scroll_y != window->paint_scroll_y)
		return 0;
	if (window->viewport_width != window->paint_viewport_width ||
	    window->viewport_height != window->paint_viewport_height) {
		return 0;
	}

	/* Succeeded: document state still matches the FCP snapshot. */
	*result = vm_value_boolean(1);
	return 0;
}

/*
 * layoutWaiting(): reports true when the page that shows the window's document
 * is to be laid out again.  It makes neither styles nor layout.
 */
static int
prelude_layout_waiting(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int waiting;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window without a document or a page that does not say has nothing waiting. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(0);
	if (window == NULL || window->document == NULL || window->host.layout_waiting == NULL)
		return 0;
	waiting = window->host.layout_waiting(window->host.context, window->document);

	/* Succeeded: the page's answer. */
	*result = vm_value_boolean(waiting);
	return 0;
}

/*
 * The names of a request's credentials mode, in the order of the BIND_CREDENTIALS_* values (a name's position is its
 * value).  Read only, for the life of the program.
 */
static const char *const prelude_credentials_names[] = {"same-origin", "omit", "include"};

/*
 * The names of a request's mode, in the order of the BIND_MODE_* values (a name's position is its value).  Read only,
 * for the life of the program.
 */
static const char *const prelude_mode_names[] = {"cors", "same-origin", "no-cors", "navigate"};

/* The names of a request's redirect mode, in the order of the BIND_REDIRECT_* values.  Read only, for the life of the program. */
static const char *const prelude_redirect_names[] = {"follow", "error", "manual"};

/* The names of a request's cache mode, in the order of the BIND_CACHE_* values.  Read only, for the life of the program. */
static const char *const prelude_cache_names[] = {"default", "no-store", "reload", "no-cache", "force-cache", "only-if-cached"};

/*
 * A script request under way: its number, the script's callback, progress
 * callback (VM_VALUE_EMPTY when absent) and upload callback (VM_VALUE_EMPTY
 * when absent), visited as heap roots until completion or cancellation, and
 * the host's handle.
 */
struct bind_request_pending {
	struct bind_request_pending *next;
	struct bind_window *window;
	unsigned long id;
	vm_value callback;
	vm_value progress;
	vm_value upload;
	void *handle;
};

/* Reads a string argument as UTF-8 (undefined and null are NULL: *present is 0). */
static int
prelude_utf8_argument(
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *out,
	int *present)
{
	vm_value value;

	/* Absent values read as no string. */
	value = js_argument(args, count, index);
	*present = vm_value_is_string(value);
	if (!*present)
		return 0;
	return vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), out);
}

/*
 * Reads a request body argument: a string as UTF-8, an ArrayBuffer, typed array or DataView as its bytes (copied,
 * since the script runs again before the host has read them), undefined and null as no body.  Anything else
 * throws a TypeError (VM_THROWN).
 */
static int
prelude_body_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *out,
	int *present)
{
	unsigned char *bytes;
	size_t length;
	vm_value value;
	int typed;
	int status;

	/* No body at all. */
	value = js_argument(args, count, index);
	*present = 0;
	if (value == VM_VALUE_UNDEFINED || value == VM_VALUE_NULL)
		return 0;

	/* A string goes out as UTF-8. */
	if (vm_value_is_string(value)) {
		status = prelude_utf8_argument(args, count, index, out, present);
		return status;
	}

	/* Bytes go out as they are. */
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(value, &bytes, &length);
	if (!typed)
		return vm_throw_type_error(realm, "A request body is a string or bytes.");
	*present = 1;
	if (length == 0U)
		return 0;
	status = wb_buffer_append(out, bytes, length);
	if (status != 0)
		return status;

	/* Succeeded: the bytes are copied. */
	return 0;
}

/*
 * Reads a captured Blob [bytes, type] record argument (undefined or null:
 * none): sets *has_blob to 1 with *bytes pointing at the record's typed
 * array's backing storage (kept live by the caller's args across GC) and
 * appends the MIME type to type; otherwise leaves *has_blob at 0.  Returns 0
 * or ENOMEM.
 */
static int
prelude_blob_argument(
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *type,
	int *has_blob,
	const unsigned char **bytes,
	size_t *length)
{
	struct vm_object *record;
	vm_value value;
	vm_value first;
	vm_value second;
	unsigned char *raw;
	size_t raw_length;
	int is_object;
	int typed;
	int is_string;
	int status;

	/* Absent or not an object. */
	*has_blob = 0;
	*bytes = NULL;
	*length = 0U;
	value = js_argument(args, count, index);
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;

	/* Must be an array holding at least [bytes, type]. */
	record = vm_object_of(value);
	if (record->kind != VM_KIND_ARRAY || record->element_capacity < 2U)
		return 0;

	/* Element 0 is the Blob's bytes (a typed array) and element 1 is its type string. */
	first = vm_object_elements(record)[0];
	second = vm_object_elements(record)[1];
	raw = NULL;
	raw_length = 0U;
	typed = js_typed_bytes(first, &raw, &raw_length);
	is_string = vm_value_is_string(second);
	if (!typed || !is_string)
		return 0;

	/* Copies the MIME type string out as UTF-8. */
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(second), type);
	if (status != 0)
		return status;

	/* Succeeded: borrows the Blob's backing bytes while the caller holds args. */
	*has_blob = 1;
	*bytes = raw;
	*length = raw_length;
	return 0;
}

/*
 * Reads what a native's body and type arguments (at first and after it) post:
 * *post is NULL when there is no body.  The pending submission a window hands
 * on is a property a page can set itself, so only the types a form sends are
 * posted: any other sets *refused.
 */
static int
prelude_post_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned first,
	struct bind_post **post,
	int *refused)
{
	struct wb_buffer body;
	struct wb_buffer type;
	int present;
	int typed;
	int form;
	int status;

	/* Nothing is posted until a body is read. */
	*post = NULL;
	*refused = 0;
	wb_buffer_init(&body);
	wb_buffer_init(&type);
	status = prelude_body_argument(realm, args, count, first, &body, &present);
	if (status != 0 || !present) {
		wb_buffer_release(&body);
		return status;
	}

	/* Its type, one of those a form's enctype names. */
	status = prelude_utf8_argument(args, count, first + 1U, &type, &typed);
	form = 0;
	if (status == 0 && typed)
		form = prelude_form_type(wb_buffer_string(&type));
	if (status == 0 && !form)
		*refused = 1;

	/* The body and type, copied, since the script runs again before the program reads them. */
	if (status == 0 && form) {
		*post = bind_post_create(wb_buffer_string(&type), (const unsigned char *)body.data, body.length);
		if (*post == NULL)
			status = ENOMEM;
	}
	wb_buffer_release(&body);
	wb_buffer_release(&type);
	if (status != 0)
		return status;

	/* Succeeded: what is posted is read, or refused. */
	return 0;
}

/* Tells whether a Content-Type is one a form's submission sends, with no line break in it. */
static int
prelude_form_type(
	const char *type)
{
	static const char multipart[] = "multipart/form-data; boundary=";
	const char *broken;
	int differs;

	/* One line. */
	broken = strpbrk(type, "\r\n");
	if (broken != NULL)
		return 0;

	/* The urlencoded and plain text bodies. */
	differs = strcmp(type, "application/x-www-form-urlencoded");
	if (differs == 0)
		return 1;
	differs = strcmp(type, "text/plain");
	if (differs == 0)
		return 1;

	/* A multipart body names its boundary. */
	differs = strncmp(type, multipart, sizeof(multipart) - 1U);
	if (differs == 0)
		return 1;

	/* Another type. */
	return 0;
}

/*
 * Reads a request's credentials mode, mode or redirect mode argument: one of the names (whose positions are the values
 * of the BIND_CREDENTIALS_*, BIND_MODE_* or BIND_REDIRECT_* defines), or undefined for the first.  Another string throws
 * a TypeError.
 */
static int
prelude_choice_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	const char *const *names,
	int name_count,
	int *choice)
{
	struct wb_buffer text;
	int present;
	int found;
	int position;
	int status;

	/* An absent value is the default. */
	*choice = 0;
	if (js_argument(args, count, index) == VM_VALUE_UNDEFINED)
		return 0;

	/* The value as text. */
	wb_buffer_init(&text);
	status = prelude_utf8_argument(args, count, index, &text, &present);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	if (!present) {
		wb_buffer_release(&text);
		return vm_throw_type_error(realm, "A request's mode and credentials are strings.");
	}

	/* Its place in the table of names. */
	found = 0;
	for (position = 0; position < name_count; position++) {
		if (strcmp(wb_buffer_string(&text), names[position]) == 0) {
			*choice = position;
			found = 1;
			break;
		}
	}
	wb_buffer_release(&text);
	if (!found)
		return vm_throw_type_error(realm, "A request's mode or credentials is not one of the known values.");

	/* Succeeded: the choice is one of the names. */
	return 0;
}

/* Visits the script callbacks retained by one pending request. */
static void
prelude_request_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct bind_request_pending *pending;

	/* Visits completion, progress, and upload callbacks. */
	pending = context;
	vm_visit_value(visitor, &pending->callback);
	vm_visit_value(visitor, &pending->progress);
	vm_visit_value(visitor, &pending->upload);
}

/* Ends a pending request: out of the window's list, its root dropped, freed. */
static void
prelude_request_end(
	struct bind_request_pending *pending)
{
	struct bind_request_pending **link;

	/* Found by pointer in the window's list. */
	link = &pending->window->requests;
	while (*link != NULL && *link != pending)
		link = &(*link)->next;
	if (*link == pending)
		*link = pending->next;
	vm_root_remove(pending->window->realm->heap, prelude_request_visit, pending);
	free(pending);
}

/* A request ended: calls the script's callback with (error, status, url, headers, body as an ArrayBuffer, type). */
static void
prelude_request_done(
	void *context,
	int error,
	int status,
	const char *url,
	const char *headers,
	const unsigned char *bytes,
	size_t length,
	int type)
{
	struct bind_request_pending *pending;
	struct bind_window *window;
	struct vm_realm *realm;
	vm_value arguments[6];
	vm_value callback;
	vm_value returned;
	int result;
	size_t mark;
	size_t slot;
	int made;

	/* The record goes before the script runs, since the script may cancel others (not this one). */
	pending = context;
	window = pending->window;
	if (getenv("BROWSER_NET_DUMP") != NULL)
		fprintf(stderr, "request %lu: done error %d status %d bytes %lu %.200s\n", pending->id, error, status, (unsigned long)length, url == NULL ? "" : url);
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 6U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 6U);
	vm_pin_local(realm->heap, &callback);
	vm_pin_local(realm->heap, &returned);

	callback = pending->callback;
	arguments[0] = vm_value_int32(error);
	arguments[1] = vm_value_int32(status);
	arguments[2] = VM_VALUE_UNDEFINED;
	arguments[3] = VM_VALUE_UNDEFINED;
	arguments[4] = VM_VALUE_UNDEFINED;
	arguments[5] = vm_value_int32(type);
	if (error == 0) {
		arguments[2] = vm_value_cell(vm_string_from_utf8(realm->heap, url == NULL ? "" : url, url == NULL ? 0 : strlen(url)));
		arguments[3] = vm_value_cell(vm_string_from_utf8(realm->heap, headers == NULL ? "" : headers, headers == NULL ? 0 : strlen(headers)));

		/* The body as bytes; a body that cannot be made reads as a request that ran out of memory. */
		made = js_typed_buffer_from(realm, bytes, bytes == NULL ? 0U : length, &arguments[4]);
		if (made != 0) {
			if (made == VM_THROWN)
				realm->exception = VM_VALUE_UNDEFINED;
			arguments[0] = vm_value_int32(ENOMEM);
			arguments[1] = vm_value_int32(0);
			arguments[2] = VM_VALUE_UNDEFINED;
			arguments[3] = VM_VALUE_UNDEFINED;
			arguments[4] = VM_VALUE_UNDEFINED;
		}
	}
	result = vm_call(realm, callback, vm_value_cell(realm->global), arguments, 6, &returned);
	(void)bind_callback_status(window, result, "a request callback");
	prelude_request_end(pending);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);
}

/*
 * The head of a response that is still coming: calls the script's progress callback with (0, status, url, headers,
 * type).  The request stays pending: its completion follows.
 */
static void
prelude_request_head(
	void *context,
	int status,
	const char *url,
	const char *headers,
	int type)
{
	struct bind_request_pending *pending;
	struct bind_window *window;
	struct vm_realm *realm;
	vm_value arguments[5];
	vm_value callback;
	vm_value returned;
	size_t mark;
	size_t slot;
	int result;

	/* The window is kept: the script may end this request, which frees the record. */
	pending = context;
	window = pending->window;
	if (getenv("BROWSER_NET_DUMP") != NULL)
		fprintf(stderr, "request %lu: head status %d\n", pending->id, status);
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 5U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 5U);
	vm_pin_local(realm->heap, &callback);
	vm_pin_local(realm->heap, &returned);

	callback = pending->progress;
	arguments[0] = vm_value_int32(0);
	arguments[1] = vm_value_int32(status);
	arguments[2] = vm_value_cell(vm_string_from_utf8(realm->heap, url == NULL ? "" : url, url == NULL ? 0 : strlen(url)));
	arguments[3] = vm_value_cell(vm_string_from_utf8(realm->heap, headers == NULL ? "" : headers, headers == NULL ? 0 : strlen(headers)));
	arguments[4] = vm_value_int32(type);
	result = vm_call(realm, callback, vm_value_cell(realm->global), arguments, 5, &returned);
	(void)bind_callback_status(window, result, "a request progress callback");

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);
}

/*
 * More of a request's body went out: calls the script's upload callback with (sent, total).  The request stays
 * pending.
 */
static void
prelude_request_sent(
	void *context,
	size_t sent,
	size_t total)
{
	struct bind_request_pending *pending;
	struct bind_window *window;
	struct vm_realm *realm;
	vm_value arguments[2];
	vm_value callback;
	vm_value returned;
	size_t mark;
	int result;

	/* The window is kept: the script may end this request, which frees the record. */
	pending = context;
	window = pending->window;
	if (pending->upload == VM_VALUE_EMPTY)
		return;
	if (getenv("BROWSER_NET_DUMP") != NULL)
		fprintf(stderr, "request %lu: sent %lu of %lu\n", pending->id, (unsigned long)sent, (unsigned long)total);
	realm = window->realm;
	callback = pending->upload;
	arguments[0] = vm_value_number((double)sent);
	arguments[1] = vm_value_number((double)total);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &returned);

	result = vm_call(realm, callback, vm_value_cell(realm->global), arguments, 2, &returned);
	(void)bind_callback_status(window, result, "a request upload callback");

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);
}

/*
 * The next bytes of the body of a response that is still coming: calls the script's progress callback with (1, bytes
 * as an ArrayBuffer).  Bytes that cannot be made into a buffer end the request with ENOMEM.
 */
static void
prelude_request_chunk(
	void *context,
	const unsigned char *bytes,
	size_t length)
{
	struct bind_request_pending *pending;
	struct bind_window *window;
	struct vm_realm *realm;
	vm_value arguments[2];
	vm_value callback;
	vm_value returned;
	int result;
	size_t mark;
	int made;

	/* The bytes as a buffer. */
	pending = context;
	window = pending->window;
	if (getenv("BROWSER_NET_DUMP") != NULL)
		fprintf(stderr, "request %lu: chunk %lu\n", pending->id, (unsigned long)length);
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 2U);
	vm_pin_local(window->realm->heap, &callback);
	vm_pin_local(window->realm->heap, &returned);

	callback = pending->progress;
	arguments[0] = vm_value_int32(1);
	made = js_typed_buffer_from(realm, bytes, length, &arguments[1]);
	if (made != 0) {
		if (made == VM_THROWN)
			realm->exception = VM_VALUE_UNDEFINED;

		/* A gap in what was handed over cannot be told from the rest: the request ends as one that ran out of memory. */
		if (pending->handle != NULL && window->host.request_cancel != NULL)
			window->host.request_cancel(window->host.context, pending->handle);
		pending->handle = NULL;
		prelude_request_done(pending, ENOMEM, 0, NULL, NULL, NULL, 0, BIND_RESPONSE_BASIC);
		goto leave;
	}

	/* The script's callback. */
	result = vm_call(realm, callback, vm_value_cell(realm->global), arguments, 2, &returned);
	(void)bind_callback_status(window, result, "a request progress callback");

leave:
	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);
}

/* Fetch's forbidden request-header names, in lower case; names that begin with "proxy-" or "sec-" are forbidden too. */
static const char *const prelude_forbidden_headers[] = { "accept-charset", "accept-encoding", "access-control-request-headers",
    "access-control-request-method", "connection", "content-length", "cookie", "cookie2", "date", "dnt", "expect", "host",
    "keep-alive", "origin", "referer", "set-cookie", "te", "trailer", "transfer-encoding", "upgrade", "via", NULL };

/* Tells whether text (length bytes) equals a lower-case word, ASCII case ignored (prefix: only its start must). */
static int
prelude_ascii_is(
	const char *text,
	size_t length,
	const char *word,
	int prefix)
{
	size_t index;
	size_t size;
	char c;

	size = strlen(word);
	if (length < size || (!prefix && length != size))
		return 0;
	for (index = 0; index < size; index++) {
		c = text[index];
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (c != word[index])
			return 0;
	}
	return 1;
}

/* Tells whether a byte may be in a header's name (an HTTP token). */
static int
prelude_token_byte(
	unsigned char c)
{
	if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
		return 1;
	return c != '\0' && strchr("!#$%&'*+-.^_`|~", c) != NULL;
}

/* Tells whether a header value (a comma-separated list) names the method CONNECT, TRACE or TRACK. */
static int
prelude_names_forbidden_method(
	const char *value,
	size_t length)
{
	size_t start;
	size_t end;
	size_t at;

	for (at = 0; at <= length; at++) {
		start = at;
		while (at < length && value[at] != ',')
			at++;
		end = at;
		while (start < end && (value[start] == ' ' || value[start] == '\t'))
			start++;
		while (end > start && (value[end - 1U] == ' ' || value[end - 1U] == '\t'))
			end--;
		if (prelude_ascii_is(value + start, end - start, "connect", 0) || prelude_ascii_is(value + start, end - start, "trace", 0) ||
		    prelude_ascii_is(value + start, end - start, "track", 0))
			return 1;
	}
	return 0;
}

/*
 * Tells whether a method is one a script's request may not use: one that is no token, CONNECT, TRACE or TRACK in any
 * case, or, for a request with a body, GET or HEAD in any case.
 */
static int
prelude_method_forbidden(
	const char *method,
	int has_body)
{
	size_t length;

	/* A byte of no token (a space, a line's end) would end the request line, or a line of the preflight that names the method. */
	for (length = 0; prelude_token_byte((unsigned char)method[length]); length++)
		;
	if (length == 0 || method[length] != '\0')
		return 1;

	/* A server that expects no body of these would read it as the next request. */
	if (has_body && (prelude_ascii_is(method, length, "get", 0) || prelude_ascii_is(method, length, "head", 0)))
		return 1;
	return prelude_ascii_is(method, length, "connect", 0) || prelude_ascii_is(method, length, "trace", 0) ||
	    prelude_ascii_is(method, length, "track", 0);
}

/* Tells whether a header (its name and value) is a forbidden request-header of Fetch, which a script may not set. */
static int
prelude_header_forbidden(
	const char *name,
	size_t name_length,
	const char *value,
	size_t value_length)
{
	size_t index;

	for (index = 0; prelude_forbidden_headers[index] != NULL; index++) {
		if (prelude_ascii_is(name, name_length, prelude_forbidden_headers[index], 0))
			return 1;
	}
	if (prelude_ascii_is(name, name_length, "proxy-", 1) || prelude_ascii_is(name, name_length, "sec-", 1))
		return 1;
	if (prelude_ascii_is(name, name_length, "x-http-method", 0) || prelude_ascii_is(name, name_length, "x-http-method-override", 0) ||
	    prelude_ascii_is(name, name_length, "x-method-override", 0))
		return prelude_names_forbidden_method(value, value_length);
	return 0;
}

/*
 * Writes the Referer a script's request to target goes out with: made from
 * the document's URL (an about:srcdoc document's requests go with the URL
 * of the document its frame is in, not its base URL), or from referrer when
 * the request named one of the document's origin ("" for none, NULL for
 * the document's), under policy (a NET_REFERRER_*; 0: the document's).
 * Nothing is written from a document that is not a web one or from an
 * opaque origin.
 */
static int
prelude_referer(
	struct bind_window *window,
	const struct net_url *target,
	const char *referrer,
	int policy,
	struct wb_buffer *out)
{
	struct net_url own;
	struct net_url given;
	struct wb_buffer source;
	struct wb_buffer text;
	int error;

	/* A request that asked for no Referer has none. */
	if (referrer != NULL && referrer[0] == '\0')
		return 0;
	wb_buffer_init(&source);
	wb_buffer_init(&text);
	error = bind_window_referrer_url(window, &source);

	/* A URL the script named stands for the document's when it is of the document's origin. */
	if (error == 0 && referrer != NULL && source.length != 0) {
		memset(&own, 0, sizeof(own));
		memset(&given, 0, sizeof(given));
		if (net_url_parse(wb_buffer_string(&source), source.length, NULL, &own) == 0 &&
		    net_url_parse(referrer, strlen(referrer), NULL, &given) == 0 && net_url_same_origin(&own, &given)) {
			wb_buffer_clear(&source);
			error = wb_buffer_append_string(&source, referrer);
		}
		net_url_release(&own);
		net_url_release(&given);
	}
	if (policy == 0)
		policy = bind_window_referrer_policy(window);
	if (error == 0)
		error = net_http_referer(wb_buffer_string(&source), target, policy, &text);
	if (error == 0 && text.length != 0)
		error = wb_buffer_printf(out, "Referer: %s\r\n", wb_buffer_string(&text));
	wb_buffer_release(&source);
	wb_buffer_release(&text);
	return error;
}

/*
 * Writes the header lines a script's request goes out with into out: each of the script's lines (lines; NULL for
 * none) whose name is a token, whose value has no CR, LF or NUL and that is not a forbidden request-header, then the
 * Referer of the window's document, or of the referrer and the policy the request named (prelude_referer).
 * frame_origin is what bind_window_request_origin gave (NULL: the page's own).  The host adds the Origin.  Returns 0
 * or ENOMEM.
 */
static int
prelude_request_headers(
	struct bind_window *window,
	const char *href,
	const char *frame_origin,
	const char *lines,
	const char *referrer,
	int policy,
	struct wb_buffer *out)
{
	struct net_url target;
	const char *end;
	const char *colon;
	const char *value;
	size_t length;
	size_t value_length;
	size_t at;
	int good;
	int error;

	/* The script's lines that may go. */
	error = 0;
	while (error == 0 && lines != NULL && *lines != '\0') {
		end = strchr(lines, '\n');
		length = end == NULL ? strlen(lines) : (size_t)(end - lines);
		if (length != 0 && lines[length - 1U] == '\r')
			length--;
		colon = memchr(lines, ':', length);
		good = colon != NULL && colon != lines;
		for (at = 0; good && lines + at < colon; at++)
			good = prelude_token_byte((unsigned char)lines[at]);
		if (good) {
			value = colon + 1;
			value_length = length - (size_t)(value - lines);
			for (at = 0; good && at < value_length; at++)
				good = value[at] != '\r' && value[at] != '\n' && value[at] != '\0';
			while (value_length != 0 && (*value == ' ' || *value == '\t')) {
				value++;
				value_length--;
			}
			good = good && !prelude_header_forbidden(lines, (size_t)(colon - lines), value, value_length);
		}
		if (good) {
			error = wb_buffer_append(out, lines, length);
			if (error == 0)
				error = wb_buffer_append_string(out, "\r\n");
		}
		lines = end == NULL ? lines + strlen(lines) : end + 1;
	}
	if (error != 0)
		return error;

	/* Only a web request has a Referer, and an opaque origin sends none. */
	if (frame_origin != NULL && strcmp(frame_origin, "null") == 0)
		return 0;
	memset(&target, 0, sizeof(target));
	if (net_url_parse(href, strlen(href), NULL, &target) == 0 && net_http_is_web(target.scheme))
		error = prelude_referer(window, &target, referrer, policy, out);
	net_url_release(&target);
	return error;
}

/*
 * send(method, url, headers, body, callback, credentials, mode, referrer, referrerPolicy, redirect, cache, progress, upload, preflight,
 * keepalive, blob, eventSource, worker): starts a
 * request; returns its number.  The body is a string (as UTF-8), an ArrayBuffer or a view (as bytes), or undefined or null for none.
 * referrer is "about:client" or absent for the document, "" for none, or a URL of the document's origin;
 * referrerPolicy is a referrer policy's token, or "" or absent for the document's; cache is a cache mode's name, or
 * absent for the default.  progress, when a function, is called while a response is still coming, with (0, status,
 * url, headers, type) for its head and then (1, bytes) for each part of its body (an ArrayBuffer), before the callback;
 * the callback still has the whole body.  upload, when a function (and progress is one too), is called with (sent, total)
 * as more of the body goes out, before the head.  preflight, when true, has a CORS request to another origin ask the
 * server's leave first even when its method and headers need none.  keepalive, when true, lets the request go on when
 * the window that made it goes.  blob, when a [bytes, type] record, carries the Blob captured for a blob: URL.
 * eventSource, when true, is an EventSource's request.  worker, when true, fetches a dedicated worker's script, which
 * no connect-src is asked about.  track, when true, fetches a <track>'s file, which no connect-src is asked about.
 */
static int
prelude_send(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_request request;
	struct bind_request_pending *pending;
	struct bind_window *window;
	struct wb_buffer method;
	struct wb_buffer href;
	struct wb_buffer headers;
	struct wb_buffer body;
	struct wb_buffer origin;
	struct wb_buffer lines;
	struct wb_buffer referrer;
	struct wb_buffer policy;
	struct wb_buffer blob_type;
	const unsigned char *blob_bytes;
	size_t blob_length;
	vm_value callback;
	vm_value progress;
	vm_value upload;
	void *handle;
	unsigned long id;
	int has_referrer;
	int has_policy;
	int has_origin;
	int has_method;
	int has_href;
	int has_headers;
	int has_body;
	int has_blob;
	int credentials;
	int mode;
	int redirect;
	int cache;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &callback);
	vm_pin_local(realm->heap, &progress);
	vm_pin_local(realm->heap, &upload);

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	callback = js_argument(args, count, 4);
	if (!vm_value_is_callable(callback))
		return vm_throw_type_error(realm, "A request needs a callback.");
	progress = js_argument(args, count, 11);
	upload = js_argument(args, count, 12);
	wb_buffer_init(&method);
	wb_buffer_init(&href);
	wb_buffer_init(&headers);
	wb_buffer_init(&body);
	wb_buffer_init(&lines);
	wb_buffer_init(&referrer);
	wb_buffer_init(&policy);
	wb_buffer_init(&blob_type);
	blob_bytes = NULL;
	blob_length = 0U;
	has_blob = 0;
	status = prelude_utf8_argument(args, count, 0, &method, &has_method);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 1, &href, &has_href);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 2, &headers, &has_headers);
	if (status == 0)
		status = prelude_body_argument(realm, args, count, 3, &body, &has_body);
	if (status == 0)
		status = prelude_choice_argument(realm, args, count, 5, prelude_credentials_names, 3, &credentials);
	if (status == 0)
		status = prelude_choice_argument(realm, args, count, 6, prelude_mode_names, 4, &mode);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 7, &referrer, &has_referrer);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 8, &policy, &has_policy);
	if (status == 0)
		status = prelude_choice_argument(realm, args, count, 9, prelude_redirect_names, 3, &redirect);
	if (status == 0)
		status = prelude_choice_argument(realm, args, count, 10, prelude_cache_names, 6, &cache);
	if (status == 0)
		status = prelude_blob_argument(args, count, 15, &blob_type, &has_blob, &blob_bytes, &blob_length);
	if (status == 0 && has_referrer && strcmp(wb_buffer_string(&referrer), "about:client") == 0)
		has_referrer = 0;
	wb_buffer_init(&origin);
	has_origin = 0;
	if (status == 0)
		status = bind_window_request_origin(window, &origin, &has_origin);
	pending = NULL;
	if (status == 0 && !has_href)
		status = EINVAL;
	if (status == 0) {
		pending = calloc(1, sizeof(*pending));
		if (pending == NULL)
			status = ENOMEM;
	}
	if (status == 0) {
		pending->window = window;
		id = ++window->next_request;
		pending->id = id;
		pending->callback = callback;
		pending->progress = VM_VALUE_EMPTY;
		pending->upload = VM_VALUE_EMPTY;
		if (vm_value_is_callable(progress)) {
			pending->progress = progress;
			if (vm_value_is_callable(upload))
				pending->upload = upload;
		}
		status = vm_root_add(realm->heap, prelude_request_visit, pending, 0U);
		if (status != 0)
			free(pending);
	}

	/* The window owns the record before the host can complete synchronously. */
	if (status == 0) {
		pending->next = window->requests;
		window->requests = pending;
		memset(&request, 0, sizeof(request));
		request.method = has_method ? wb_buffer_string(&method) : "GET";
		request.href = wb_buffer_string(&href);
		status = EACCES;
		if (!prelude_method_forbidden(request.method, has_body))
			status = prelude_request_headers(window, request.href, has_origin ? wb_buffer_string(&origin) : NULL,
			    has_headers ? wb_buffer_string(&headers) : NULL, has_referrer ? wb_buffer_string(&referrer) : NULL,
			    has_policy ? net_referrer_policy_parse(wb_buffer_string(&policy), policy.length, NET_REFERRER_PARSE_TOKEN) : 0, &lines);
		request.headers = lines.length != 0 ? wb_buffer_string(&lines) : NULL;
		request.body = has_body ? (const unsigned char *)(body.data == NULL ? "" : (const char *)body.data) : NULL;
		request.body_length = body.length;
		request.credentials = credentials;
		request.mode = mode;
		request.origin = has_origin ? wb_buffer_string(&origin) : NULL;
		request.window = window;
		request.redirect = redirect;
		request.cache = cache;
		request.preflight = vm_to_boolean(js_argument(args, count, 13));
		request.keepalive = vm_to_boolean(js_argument(args, count, 14));
		request.event_source = vm_to_boolean(js_argument(args, count, 16));
		request.worker = vm_to_boolean(js_argument(args, count, 17));
		request.track = vm_to_boolean(js_argument(args, count, 18));
		request.blob = has_blob;
		request.blob_bytes = blob_bytes;
		request.blob_length = blob_length;
		request.blob_type = has_blob ? wb_buffer_string(&blob_type) : NULL;
		if (pending->progress != VM_VALUE_EMPTY) {
			request.head = prelude_request_head;
			request.chunk = prelude_request_chunk;
			if (pending->upload != VM_VALUE_EMPTY)
				request.sent = prelude_request_sent;
		}
		handle = NULL;
		if (status == 0) {
			status = ENOSYS;
			if (window->host.request != NULL && !window->detached)
				status = window->host.request(window->host.context, &request, prelude_request_done, pending, &handle);
		}
		if (getenv("BROWSER_NET_DUMP") != NULL)
			fprintf(stderr, "request %lu: %s %.200s (body %lu) credentials=%d mode=%d -> start %d\n", id, request.method, request.href,
			    (unsigned long)body.length, request.credentials, request.mode, status);

		/* A request that did not start tells the script it failed (it did not finish yet). */
		if (status != 0) {
			for (pending = window->requests; pending != NULL && pending->id != id; pending = pending->next)
				;
			if (pending != NULL)
				prelude_request_done(pending, status, 0, NULL, NULL, NULL, 0, BIND_RESPONSE_BASIC);
			status = 0;
		} else {
			/* Still pending: the host's handle is kept for a cancel. */
			for (pending = window->requests; pending != NULL && pending->id != id; pending = pending->next)
				;
			if (pending != NULL)
				pending->handle = handle;
		}
		*result = vm_value_int32((int32_t)id);
	}
	wb_buffer_release(&method);
	wb_buffer_release(&href);
	wb_buffer_release(&headers);
	wb_buffer_release(&body);
	wb_buffer_release(&origin);
	wb_buffer_release(&lines);
	wb_buffer_release(&referrer);
	wb_buffer_release(&policy);
	wb_buffer_release(&blob_type);
	return status;
}

/* eventSources(delta): counts an EventSource of the window that is opened (1) or closed (-1), for the page to keep. */
static int
prelude_event_sources(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int delta;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	delta = vm_value_as_int32(js_argument(args, count, 0));

	/* The count never goes below none. */
	if (delta > 0)
		window->event_sources++;
	else if (delta < 0 && window->event_sources != 0U)
		window->event_sources--;

	/* Succeeded: counted. */
	return 0;
}

/* cancel(id): ends a request whose callback has not been called (the callback is dropped). */
static int
prelude_cancel(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_request_pending *pending;
	struct bind_window *window;
	unsigned long id;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	id = (unsigned long)vm_value_as_int32(js_argument(args, count, 0));
	*result = VM_VALUE_UNDEFINED;
	for (pending = window->requests; pending != NULL; pending = pending->next) {
		if (pending->id != id)
			continue;
		if (pending->handle != NULL && window->host.request_cancel != NULL)
			window->host.request_cancel(window->host.context, pending->handle);
		prelude_request_end(pending);
		break;
	}
	return 0;
}

/* syncGet(url): the final URL and body (an ArrayBuffer) of a blocking GET as [url, body], or null. */
static int
prelude_sync_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer href;
	struct wb_buffer bytes;
	struct wb_buffer final_url;
	struct wb_buffer origin;
	vm_value parts[2];
	struct bind_csp_request check;
	int allowed;
	int given;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	wb_buffer_init(&href);
	wb_buffer_init(&bytes);
	wb_buffer_init(&final_url);
	wb_buffer_init(&origin);
	given = 0;
	status = prelude_utf8_argument(args, count, 0, &href, &present);

	/* Keeps in slots what is read after a call that may collect. */
	parts[0] = VM_VALUE_UNDEFINED;
	parts[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 2U);

	/* A frame of its own origin reads no local resource (a data: URL carries its own bytes). */
	if (status == 0 && present)
		status = bind_window_request_origin(window, &origin, &given);
	if (status == 0 && given && strncmp(wb_buffer_string(&href), "data:", 5U) != 0)
		status = EACCES;

	/* The connect-src of the window asks about it too (a web URL is asked about where the request is made). */
	if (status == 0 && present && window->csp_count != 0) {
		memset(&check, 0, sizeof(check));
		check.kind = BIND_CSP_CONNECT;
		check.url = wb_buffer_string(&href);
		status = bind_csp_check(window, &check, &allowed, NULL);
		if (status == 0 && !allowed)
			status = EACCES;
	}
	if (status == 0 && present && window->host.fetch_sync != NULL)
		status = window->host.fetch_sync(window->host.context, wb_buffer_string(&href), &bytes, &final_url);
	else if (status == 0)
		status = ENOSYS;
	if (getenv("BROWSER_NET_DUMP") != NULL)
		fprintf(stderr, "xhr: %.200s -> status %d bytes %lu\n", present ? wb_buffer_string(&href) : "", status, (unsigned long)bytes.length);
	if (status == 0) {
		parts[0] = vm_value_cell(vm_string_from_utf8(realm->heap, final_url.data == NULL ? "" : wb_buffer_string(&final_url), final_url.length));
		status = js_typed_buffer_from(realm, bytes.data, bytes.length, &parts[1]);
		if (status == 0)
			status = js_builtin_array(realm, parts, 2, result);
	} else if (status != ENOMEM) {
		status = 0;
	}
	wb_buffer_release(&href);
	wb_buffer_release(&bytes);
	wb_buffer_release(&final_url);
	wb_buffer_release(&origin);
	return status;
}

/* What a synchronous request's done callback copied: its error, status, final URL, header lines and body. */
struct prelude_sync_result {
	int error;
	int status;
	int copy_error;
	struct wb_buffer url;
	struct wb_buffer headers;
	struct wb_buffer body;
};

/* A synchronous request ended: its response is copied before the host's buffers go. */
static void
prelude_sync_done(
	void *context,
	int error,
	int status,
	const char *url,
	const char *headers,
	const unsigned char *bytes,
	size_t length,
	int type)
{
	struct prelude_sync_result *got;

	UNUSED_PARAMETER(type);
	got = context;
	got->error = error;
	got->status = status;
	if (error != 0)
		return;
	got->copy_error = wb_buffer_append_string(&got->url, url == NULL ? "" : url);
	if (got->copy_error == 0)
		got->copy_error = wb_buffer_append_string(&got->headers, headers == NULL ? "" : headers);
	if (got->copy_error == 0 && length != 0U)
		got->copy_error = wb_buffer_append(&got->body, bytes, length);
}

/*
 * syncSend(method, url, headers, body, credentials, mode, blob): a blocking
 * request with its method, header lines, body (a string or bytes; undefined or
 * null: none), and optional captured Blob [bytes, type] record as [status,
 * url, headerLines, body as an ArrayBuffer], or null when no response came.
 */
static int
prelude_sync_send(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct prelude_sync_result got;
	struct bind_request request;
	struct bind_window *window;
	struct wb_buffer method;
	struct wb_buffer href;
	struct wb_buffer headers;
	struct wb_buffer body;
	struct wb_buffer origin;
	struct wb_buffer lines;
	struct wb_buffer blob_type;
	const unsigned char *blob_bytes;
	size_t blob_length;
	vm_value parts[4];
	int has_origin;
	int has_method;
	int has_href;
	int has_headers;
	int has_body;
	int has_blob;
	int credentials;
	int mode;
	size_t slot;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	memset(&got, 0, sizeof(got));
	wb_buffer_init(&got.url);
	wb_buffer_init(&got.headers);
	wb_buffer_init(&got.body);
	wb_buffer_init(&method);
	wb_buffer_init(&href);
	wb_buffer_init(&headers);
	wb_buffer_init(&body);
	wb_buffer_init(&origin);
	wb_buffer_init(&lines);
	wb_buffer_init(&blob_type);
	blob_bytes = NULL;
	blob_length = 0U;
	has_blob = 0;
	has_origin = 0;

	/* The arguments as UTF-8. */
	status = prelude_utf8_argument(args, count, 0, &method, &has_method);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 1, &href, &has_href);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 2, &headers, &has_headers);
	if (status == 0)
		status = prelude_body_argument(realm, args, count, 3, &body, &has_body);
	if (status == 0)
		status = prelude_choice_argument(realm, args, count, 4, prelude_credentials_names, 3, &credentials);
	if (status == 0)
		status = prelude_choice_argument(realm, args, count, 5, prelude_mode_names, 4, &mode);
	if (status == 0)
		status = prelude_blob_argument(args, count, 6, &blob_type, &has_blob, &blob_bytes, &blob_length);
	if (status == 0 && (!has_href || window->host.request_sync == NULL || window->detached))
		status = ENOSYS;
	if (status == 0)
		status = bind_window_request_origin(window, &origin, &has_origin);

	/* The request, waited for; done copies the response into got. */
	if (status == 0) {
		memset(&request, 0, sizeof(request));
		request.method = has_method ? wb_buffer_string(&method) : "GET";
		request.href = wb_buffer_string(&href);
		status = EACCES;
		if (!prelude_method_forbidden(request.method, has_body))
			status = prelude_request_headers(window, request.href, has_origin ? wb_buffer_string(&origin) : NULL,
			    has_headers ? wb_buffer_string(&headers) : NULL, NULL, 0, &lines);
		request.headers = lines.length != 0 ? wb_buffer_string(&lines) : NULL;
		request.body = has_body ? (const unsigned char *)(body.data == NULL ? "" : (const char *)body.data) : NULL;
		request.body_length = body.length;
		request.credentials = credentials;
		request.mode = mode;
		request.origin = has_origin ? wb_buffer_string(&origin) : NULL;
		request.window = window;
		request.blob = has_blob;
		request.blob_bytes = blob_bytes;
		request.blob_length = blob_length;
		request.blob_type = has_blob ? wb_buffer_string(&blob_type) : NULL;
		got.error = ENOSYS;
		if (status == 0)
			status = window->host.request_sync(window->host.context, &request, prelude_sync_done, &got);
		if (status == 0)
			status = got.error != 0 ? got.error : got.copy_error;
		if (getenv("BROWSER_NET_DUMP") != NULL)
			fprintf(stderr, "sync request: %s %.200s (body %lu) credentials=%d mode=%d -> error %d status %d bytes %lu\n", request.method,
			    request.href, (unsigned long)body.length, request.credentials, request.mode, status, got.status, (unsigned long)got.body.length);
	}

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < 4U; slot++)
		parts[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 4U);

	/* The response as [status, url, headerLines, body]. */
	if (status == 0) {
		parts[0] = vm_value_int32(got.status);
		status = vm_string_new_utf8(realm->heap, got.url.data == NULL ? "" : wb_buffer_string(&got.url), got.url.length, &parts[1]);
		if (status == 0)
			status = vm_string_new_utf8(realm->heap, got.headers.data == NULL ? "" : wb_buffer_string(&got.headers), got.headers.length, &parts[2]);
		if (status == 0)
			status = js_typed_buffer_from(realm, got.body.data, got.body.length, &parts[3]);
		if (status == 0)
			status = js_builtin_array(realm, parts, 4, result);
	} else if (status != ENOMEM) {
		/* No response: null, which the script reports as a network error. */
		status = 0;
	}
	wb_buffer_release(&got.url);
	wb_buffer_release(&got.headers);
	wb_buffer_release(&got.body);
	wb_buffer_release(&method);
	wb_buffer_release(&href);
	wb_buffer_release(&headers);
	wb_buffer_release(&body);
	wb_buffer_release(&origin);
	wb_buffer_release(&lines);
	wb_buffer_release(&blob_type);
	return status;
}

/*
 * headerLine(name, value): one line, "name: value" and its end, of the headers
 * of a script's request.  A TypeError when either is no string, the name is no
 * token or the value has a CR, LF or NUL: once the lines are one string, a line
 * a value added could not be told from another.
 */
static int
prelude_header_line(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer name;
	struct wb_buffer value;
	struct wb_buffer line;
	struct vm_string *string;
	size_t at;
	int has_name;
	int has_value;
	int good;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The buffers, with neither string read yet. */
	wb_buffer_init(&name);
	wb_buffer_init(&value);
	wb_buffer_init(&line);
	has_name = 0;
	has_value = 0;

	/* The two strings as UTF-8. */
	status = prelude_utf8_argument(args, count, 0, &name, &has_name);
	if (status == 0)
		status = prelude_utf8_argument(args, count, 1, &value, &has_value);

	/* The name is a token; every byte of its length is looked at, so that a NUL does not end the look. */
	if (status == 0) {
		good = has_name && name.length != 0;
		for (at = 0; good && at < name.length; at++)
			good = prelude_token_byte(name.data[at]);
		if (!good)
			status = vm_throw_type_error(realm, "Invalid header name.");
	}

	/* The value has nothing that ends a line, or the string. */
	if (status == 0) {
		good = has_value;
		for (at = 0; good && at < value.length; at++)
			good = value.data[at] != '\r' && value.data[at] != '\n' && value.data[at] != '\0';
		if (!good)
			status = vm_throw_type_error(realm, "Invalid header value.");
	}

	/* The line, as the string the prelude joins with the others. */
	if (status == 0)
		status = wb_buffer_append(&line, name.data, name.length);
	if (status == 0)
		status = wb_buffer_append_string(&line, ": ");
	if (status == 0 && value.length != 0)
		status = wb_buffer_append(&line, value.data, value.length);
	if (status == 0)
		status = wb_buffer_append_string(&line, "\r\n");
	if (status == 0) {
		string = vm_string_from_utf8(realm->heap, wb_buffer_string(&line), line.length);
		if (string == NULL)
			status = ENOMEM;
		else
			*result = vm_value_cell(string);
	}
	wb_buffer_release(&name);
	wb_buffer_release(&value);
	wb_buffer_release(&line);

	/* Reports why there is no line. */
	if (status != 0)
		return status;

	/* Succeeded: the line. */
	return 0;
}

/* encode(string): the UTF-8 of a string as a Uint8Array, a lone surrogate as U+FFFD.  Another value throws a TypeError. */
static int
prelude_encode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer out;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The bytes, gathered outside the heap. */
	wb_buffer_init(&out);
	status = prelude_utf8_argument(args, count, 0, &out, &present);
	if (status == 0 && !present)
		status = vm_throw_type_error(realm, "Only a string can be encoded.");

	/* The array has a copy of them. */
	if (status == 0)
		status = js_typed_uint8_from(realm, out.data, out.length, result);
	wb_buffer_release(&out);
	if (status != 0)
		return status;

	/* Succeeded: the bytes. */
	return 0;
}

/*
 * decode(buffer): the text of an ArrayBuffer, typed array or DataView read as UTF-8, less one byte order mark at its
 * start.  A sequence that is not UTF-8 reads as U+FFFD.  Another value throws a TypeError.
 */
static int
prelude_decode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	unsigned char *bytes;
	size_t length;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only bytes are text to decode. */
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 0), &bytes, &length);
	if (!typed)
		return vm_throw_type_error(realm, "Only bytes can be decoded.");

	/* A byte order mark at the start is not part of the text. */
	if (length >= 3U && bytes[0] == 0xEFU && bytes[1] == 0xBBU && bytes[2] == 0xBFU) {
		bytes += 3;
		length -= 3U;
	}

	/* The text. */
	string = vm_string_from_utf8(realm->heap, bytes == NULL ? "" : (const char *)bytes, length);
	if (string == NULL) {
		/* More bytes than a string has characters are taken for a text too long, which is the script's error. */
		if (length > VM_STRING_LENGTH_MAX) {
			status = vm_throw_string_length(realm);
			return status;
		}

		/* Otherwise memory ran out. */
		return ENOMEM;
	}

	/* Succeeded: the string. */
	*result = vm_value_cell(string);
	return 0;
}

/*
 * decodeText(buffer, label, sniff): the text of an ArrayBuffer, typed array or DataView read in the encoding a label names,
 * as [text, encoding], the encoding being the number (enum wb_encoding) of the one it was read in: a byte order mark
 * wins over the label.  With no label, or one that names no encoding, sniff 1 reads
 * the encoding a meta element names (the prescan of an HTML document) and sniff 2 reads the one an XML declaration
 * names; UTF-8 is read when there is still none.  Another value throws a TypeError.
 */
static int
prelude_decode_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units text;
	struct wb_units label_units;
	struct vm_string *label_string;
	vm_value parts[2];
	unsigned char *bytes;
	size_t length;
	double sniff_value;
	int sniff;
	int encoding;
	int used;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The label, when there is one: null and undefined are none. */
	encoding = WB_ENCODING_NONE;
	wb_units_init(&label_units);
	if (js_argument(args, count, 1) != VM_VALUE_NULL && js_argument(args, count, 1) != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, js_argument(args, count, 1), &label_string);
		if (status != 0)
			return status;
		status = vm_string_append_units(label_string, &label_units);
		if (status != 0) {
			wb_units_release(&label_units);
			return status;
		}
		encoding = wb_encoding_from_label(label_units.data, label_units.length);
		wb_units_release(&label_units);
	}

	/* What to sniff when the label names no encoding. */
	status = vm_to_number(realm, js_argument(args, count, 2), &sniff_value);
	if (status != 0)
		return status;
	sniff = sniff_value == 1.0 ? 1 : sniff_value == 2.0 ? 2 : 0;

	/* Only bytes are text to decode. */
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 0), &bytes, &length);
	if (!typed)
		return vm_throw_type_error(realm, "Only bytes can be decoded.");

	/* The encoding the bytes themselves declare, when the label named none. */
	if (encoding == WB_ENCODING_NONE && sniff == 1)
		encoding = html_encoding_prescan(bytes, length);
	if (encoding == WB_ENCODING_NONE && sniff == 2)
		encoding = wb_encoding_xml_declared(bytes, length);
	if (encoding == WB_ENCODING_NONE)
		encoding = WB_ENCODING_UTF_8;

	/* The text. */
	wb_units_init(&text);
	used = WB_ENCODING_UTF_8;
	status = wb_encoding_decode(encoding, bytes, length, &text, &used);
	if (status != 0) {
		wb_units_release(&text);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	parts[0] = VM_VALUE_UNDEFINED;
	parts[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 2U);

	/* The text as a string (a text longer than a string may be is the script's error). */
	status = vm_value_from_units(realm, text.data, text.length, &parts[0]);
	wb_units_release(&text);
	if (status != 0)
		return status;

	/* Succeeded: the text and the number of the encoding. */
	parts[1] = vm_value_int32(used);
	return js_builtin_array(realm, parts, 2, result);
}

/*
 * integrityMatches(metadata, buffer): whether the bytes of an ArrayBuffer, typed array or DataView match integrity
 * metadata (wb_integrity_matches).  Another value than bytes throws a TypeError.
 */
static int
prelude_integrity_matches(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	struct wb_buffer metadata;
	unsigned char *bytes;
	size_t length;
	int matches;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The metadata as text. */
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;

	/* Only bytes have a digest. */
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 1), &bytes, &length);
	if (!typed)
		return vm_throw_type_error(realm, "Only bytes can be judged by integrity metadata.");

	/* Whether they match. */
	wb_buffer_init(&metadata);
	status = vm_string_to_utf8(string, &metadata);
	if (status != 0) {
		wb_buffer_release(&metadata);
		return status;
	}
	matches = wb_integrity_matches(wb_buffer_string(&metadata), bytes, length);
	wb_buffer_release(&metadata);
	*result = vm_value_boolean(matches);
	return 0;
}

/*
 * Follows a hyperlink a script clicked (an a or area element, or SVG's a).
 *
 * The prelude's function navigates to the link's URL; an exception it throws
 * is reported like a listener's.  user holds BIND_CLICK_USER for the person's
 * click and BIND_CLICK_APART for a link wanted in a window behind the page.
 */
int
bind_follow_hyperlink(
	struct bind_window *window,
	struct dom_element *element,
	int user)
{
	struct vm_realm *realm;
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	int status;

	/* Nothing follows links before the prelude sets its function. */
	realm = window->realm;
	if (window->follow_hyperlink == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 3U);
	vm_pin_local(window->realm->heap, &returned);

	/* The element's object. */
	status = bind_wrap(window, &element->node, &arguments[0]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[1] = vm_value_boolean((user & BIND_CLICK_USER) != 0);
	arguments[2] = vm_value_boolean((user & BIND_CLICK_APART) != 0);

	/* The function navigates. */
	status = vm_call(realm, vm_value_cell(window->follow_hyperlink), VM_VALUE_UNDEFINED, arguments, 3, &returned);
	if (status == VM_THROWN) {
		bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(window->realm->heap, mark, 0);
	}
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the link is followed. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Submits a form the user activated in a window: checks its controls'
 * constraints unless novalidate or the submitter's formnovalidate says not
 * to, then fires submit at it (a SubmitEvent with the submitter, NULL for
 * none) and, unless a control is invalid or a listener cancels it, hands the form to the prelude, which navigates the window
 * its target names.  user says the user started it.  *canceled says the
 * submission was canceled.
 */
int
bind_submit_form(
	struct bind_window *window,
	struct dom_element *form,
	struct dom_element *submitter,
	int user,
	int *canceled)
{
	struct vm_cell *roots[2];
	struct vm_realm *realm;
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	size_t slot;
	int valid;
	int checks;
	int status;

	/* The window of the form's document, whose prelude submits it. */
	*canceled = 1;
	if (form->node.document->view != NULL)
		window = form->node.document->view;
	realm = window->realm;

	/* The form and the submitter stay alive through the listeners and the wrapping (no stack is scanned). */
	roots[0] = &form->node.cell;
	roots[1] = NULL;
	if (submitter != NULL)
		roots[1] = &submitter->node.cell;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}

	/* A try to submit counts as the user's interaction with the controls the form owns, unless the form is already submitting or building its entry list. */
	if (!form->firing_submission_events && !form->constructing_entry_list)
		dom_form_set_user_validity(form);

	/*
	 * The constraints of the form's controls, unless novalidate or
	 * formnovalidate skips them; an invalid control stops the submission.
	 * The guard keeps a listener of invalid from submitting the form again.
	 */
	valid = 1;
	checks = (window->sandbox & BIND_SANDBOX_FORMS) == 0U && window->validate_form != NULL;
	if (form->firing_submission_events || form->constructing_entry_list)
		checks = 0;
	if (dom_attribute_ascii(form, "novalidate") != NULL || (submitter != NULL && dom_attribute_ascii(submitter, "formnovalidate") != NULL))
		checks = 0;
	if (checks) {
		form->firing_submission_events = 1;
		status = prelude_validate_submission(window, form, &valid);
		form->firing_submission_events = 0;
	}

	/*
	 * The submit event, which a listener may cancel.  A form in a sandbox that
	 * allows no forms fires none: the submission says why it is refused, as
	 * other browsers do.
	 */
	if ((window->sandbox & BIND_SANDBOX_FORMS) != 0U)
		*canceled = 0;
	else if (status == 0 && valid)
		status = bind_submit_event(window, form, submitter, canceled);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 3U);
	vm_pin_local(realm->heap, &returned);

	/* The prelude's function, with the form's and the submitter's objects, unless canceled or not set yet. */
	if (status == 0 && !*canceled && window->submit_form != NULL) {
		arguments[1] = VM_VALUE_NULL;
		arguments[2] = vm_value_boolean(user);
		status = bind_wrap(window, &form->node, &arguments[0]);
		if (status == 0 && submitter != NULL)
			status = bind_wrap(window, &submitter->node, &arguments[1]);
		if (status == 0)
			status = vm_call(realm, vm_value_cell(window->submit_form), VM_VALUE_UNDEFINED, arguments, 3, &returned);

		/* A script's exception is the console's, not an error of the page. */
		if (status == VM_THROWN) {
			bind_report_exception(window, realm->exception);
			realm->exception = VM_VALUE_UNDEFINED;
			status = 0;
		}
	}

	/* The roots, released whatever happened. */
	vm_heap_remove_root(realm->heap, &roots[1]);
	vm_heap_remove_root(realm->heap, &roots[0]);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/*
 * Resets a form: fires reset at it (it bubbles and can be canceled) and, unless a listener cancels it, puts
 * each control the form owns back to its default.  A form of a document shown in no window, or one being
 * reset already (a reset listener resetting it again), is not reset.  *canceled says it was not reset.
 */
int
bind_reset_form(
	struct bind_window *window,
	struct dom_element *form,
	int *canceled)
{
	struct vm_cell *root;
	struct vm_realm *realm;
	int status;

	/* The window of the form's document, whose listeners hear of it. */
	*canceled = 1;
	if (form->node.document->view == NULL || form->resetting)
		return 0;
	window = form->node.document->view;
	realm = window->realm;

	/* The form stays alive through the listeners (no stack is scanned). */
	root = &form->node.cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* The reset event, then the controls' defaults unless a listener canceled it. */
	form->resetting = 1;
	status = bind_fire_event(window, &form->node, "reset", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE, canceled);
	if (status == 0 && !*canceled)
		status = dom_form_reset(form);
	if (status == 0 && !*canceled)
		status = bind_form_reset_outputs(realm, form);

	/* The form-associated custom elements are told after the other controls have their defaults back. */
	if (status == 0 && !*canceled)
		status = bind_mutation_forms_reset(window, form);
	form->resetting = 0;

	/* The root, released whatever happened. */
	vm_heap_remove_root(realm->heap, &root);
	return status;
}

/* Lets go of the window's pending script requests with its host and forgets them (their callbacks are not called; one kept alive may go on). */
void
bind_requests_cancel(
	struct bind_window *window)
{
	struct bind_request_pending *pending;

	/* Each host request, then the records. */
	for (pending = window->requests; pending != NULL; pending = pending->next) {
		if (pending->handle != NULL && window->host.request_leave != NULL)
			window->host.request_leave(window->host.context, pending->handle);
		else if (pending->handle != NULL && window->host.request_cancel != NULL)
			window->host.request_cancel(window->host.context, pending->handle);
		pending->handle = NULL;
	}
	bind_requests_release(window);
}

/* Forgets the window's pending script requests (the page cancelled their host requests). */
void
bind_requests_release(
	struct bind_window *window)
{
	struct bind_request_pending *next;
	struct bind_request_pending *pending;

	/* Each record's root and memory. */
	pending = window->requests;
	while (pending != NULL) {
		next = pending->next;
		vm_root_remove(window->realm->heap, prelude_request_visit, pending);
		free(pending);
		pending = next;
	}
	window->requests = NULL;
}

/* Runs a prelude source (its pieces, in order) with its natives (the first argument) and the global object. */
static int
prelude_run(
	struct bind_window *window,
	const struct prelude_piece *pieces,
	size_t count,
	vm_value first)
{
	struct vm_realm *realm;
	vm_value function;
	vm_value arguments[2];
	vm_value ignored;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 2U);
	vm_pin_argument(window->realm->heap, &first);
	vm_pin_local(window->realm->heap, &function);
	vm_pin_local(window->realm->heap, &ignored);

	/* A heap keeps the compiled code of a source, which each of its realms runs without parsing the text again. */
	realm = window->realm;
	status = js_builtin_run_kept(realm, pieces, &function);
	if (status == ENOENT)
		status = prelude_compile(window, pieces, count, &function);
	if (status != 0) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = status == ENOMEM ? status : 0;
		return vm_pin_return(window->realm->heap, mark, status);
	}
	arguments[0] = first;
	arguments[1] = vm_value_cell(realm->global);
	status = vm_call(realm, function, VM_VALUE_UNDEFINED, arguments, 2, &ignored);
	if (status != 0) {
		/* A failure of the prelude leaves the rest of the page working. */
		if (getenv("BROWSER_NET_DUMP") != NULL && status == VM_THROWN)
			bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		status = status == ENOMEM ? status : 0;
		return vm_pin_return(window->realm->heap, mark, status);
	}
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Compiles a prelude source (its pieces, in order) for the heap to keep, and runs it to get its function. */
static int
prelude_compile(
	struct bind_window *window,
	const struct prelude_piece *pieces,
	size_t count,
	vm_value *function)
{
	struct vm_realm *realm;
	struct vm_string *source;
	char *text;
	size_t size;
	size_t index;
	int status;

	/* The pieces joined, for the engine reads the source as one text. */
	size = 0;
	for (index = 0; index < count; index++)
		size += pieces[index].size;
	text = malloc(size + 1U);
	if (text == NULL)
		return ENOMEM;
	size = 0;
	for (index = 0; index < count; index++) {
		memcpy(text + size, pieces[index].text, pieces[index].size);
		size += pieces[index].size;
	}

	/* The source is a function of the natives and the global object. */
	realm = window->realm;
	source = vm_string_fixed_utf8(realm->heap, text, size);
	free(text);
	if (source == NULL)
		return ENOMEM;
	status = js_builtin_evaluate_keep(realm, pieces, source, 0, function);
	if (status != 0)
		return status;

	/* Succeeded: the prelude function is ready. */
	return 0;
}

/*
 * Gives the function a script group's source evaluates to.  The heap keeps the compiled code of a group, which each
 * realm runs without parsing the text again; the function is made in the realm of the call.  0 with *function, ENOENT
 * for a group that is not there, or an error number (VM_THROWN with the exception the evaluation threw).
 */
int
bind_prelude_group(
	struct vm_realm *realm,
	const char *name,
	vm_value *function)
{
	const struct prelude_group *group;
	struct bind_window *window;
	size_t index;
	int status;

	/* The group of the name. */
	group = NULL;
	for (index = 0; index < sizeof(prelude_groups) / sizeof(prelude_groups[0]); index++) {
		if (strcmp(prelude_groups[index].name, name) == 0) {
			group = &prelude_groups[index];
			break;
		}
	}
	if (group == NULL)
		return ENOENT;

	/* The code kept for the heap, or compiled now. */
	status = js_builtin_run_kept(realm, group->pieces, function);
	if (status != ENOENT)
		return status;
	window = bind_window_of(realm);
	if (window == NULL)
		return EINVAL;
	return prelude_compile(window, group->pieces, group->count, function);
}

/* Installs the prelude's objects on the window's global object. */
int
bind_install_prelude(
	struct bind_window *window)
{
	struct vm_realm *realm;
	struct vm_function *function;
	vm_value natives;
	vm_value shared;
	vm_value clone_helpers;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &clone_helpers);
	vm_pin_local(window->realm->heap, &natives);
	vm_pin_local(window->realm->heap, &shared);

	/* The page's own objects over the URL parser, the document's URL and scrolling, trusted dispatch, links and node places (no prototype: no member the page could add to Object.prototype is found through it). */
	realm = window->realm;
	natives = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (natives == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);

	/* The object the two preludes share, which the page never sees (no prototype for the page to add members to). */
	shared = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (shared == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	clone_helpers = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (clone_helpers == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	window->clone_prelude = vm_value_as_cell(clone_helpers);
	status = js_builtin_value(realm, vm_object_of(shared), "clone", clone_helpers, JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "brandPlatform", 2, prelude_brand_platform, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(shared), "brandPlatform", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "slot", 1, prelude_slot, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(shared), "slot", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "shared", shared, JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "parseURL", 2, bind_prelude_parse_url, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "parseURL", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setURL", 1, prelude_set_url, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setURL", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "navigateFrame", 6, prelude_navigate_frame, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "navigateFrame", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = bind_session_install(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_compression_install(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_typed_om_install(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_abort_install(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_custom_registry_install(realm, vm_object_of(natives));
	if (status == 0)
		status = js_builtin_function(realm, "keepCss", 2, prelude_keep_css, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "keepCss", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "keepAnimatedValue", 2, prelude_keep_animated_value, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "keepAnimatedValue", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssSupports", 2, bind_css_supports, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssSupports", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "hasListeners", 1, prelude_has_listeners, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "hasListeners", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "keepListeners", 1, prelude_keep_listeners, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "keepListeners", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "takeListeners", 0, prelude_take_listeners, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "takeListeners", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "giveNavigation", 2, prelude_give_navigation, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "giveNavigation", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "takeNavigation", 0, prelude_take_navigation, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "takeNavigation", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "navigateTop", 2, prelude_navigate_top, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "navigateTop", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "openWindow", 8, prelude_open_window, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "openWindow", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "openReach", 2, prelude_open_reach, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "openReach", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "canOpenWindow", 0, prelude_can_open_window, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "canOpenWindow", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "openerWindow", 0, prelude_opener_window, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "openerWindow", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "openerLeave", 1, prelude_opener_leave, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "openerLeave", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "planForm", 1, prelude_plan_form, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "planForm", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "planTake", 2, prelude_plan_take, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "planTake", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "loadEnded", 0, prelude_load_ended, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "loadEnded", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "dropRefresh", 1, prelude_drop_refresh, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "dropRefresh", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "refreshDropped", 0, prelude_refresh_dropped, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "refreshDropped", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "stopLoading", 0, prelude_stop_loading, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "stopLoading", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "navigatorLocal", 0, prelude_navigator_local, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "navigatorLocal", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "navigatorBase", 0, prelude_navigator_base, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "navigatorBase", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fullyActive", 0, prelude_fully_active, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fullyActive", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "storedCloner", 0, prelude_stored_cloner, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "storedCloner", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "initialBlank", 0, prelude_initial_blank, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "initialBlank", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "colorScheme", 0, prelude_color_scheme, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "colorScheme", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timeZone", 0, prelude_time_zone, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timeZone", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "language", 0, prelude_language, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "language", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "intlData", 1, prelude_intl_data, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "intlData", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "collate", 6, prelude_collate, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "collate", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "segmentEnds", 4, prelude_segment_ends, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "segmentEnds", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "zoneData", 0, prelude_zone_data, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "zoneData", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameElement", 0, prelude_frame_element, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameElement", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "eventTrusted", 1, prelude_event_trusted, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "eventTrusted", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "eventUninitialize", 1, prelude_event_uninitialize, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "eventUninitialize", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlDisabled", 1, prelude_control_disabled, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlDisabled", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "imageWanted", 1, prelude_image_wanted, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "imageWanted", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlStepMismatch", 1, prelude_control_step_mismatch, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlStepMismatch", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlDatetimePartial", 1, prelude_control_datetime_partial, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlDatetimePartial", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlText", 1, prelude_control_text, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlText", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlSetCustomError", 2, prelude_control_set_custom_error, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlSetCustomError", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlUserEdited", 1, prelude_control_user_edited, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlUserEdited", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "documentBase", 1, prelude_document_base, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "documentBase", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "scrollToFragment", 1, prelude_scroll_fragment, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "scrollToFragment", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fire", 3, prelude_fire, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fire", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "elementTarget", 2, prelude_element_target, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "elementTarget", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "formQuery", 2, prelude_form_query, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "formQuery", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "formBytes", 2, prelude_form_bytes, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "formBytes", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "formActionAllowed", 2, prelude_form_action_allowed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "formActionAllowed", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sendForm", 4, prelude_send_form, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sendForm", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "postThrough", 4, prelude_post_through, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "postThrough", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "registry", 1, prelude_registry, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "registry", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "method", 1, prelude_method, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "method", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "publish", 2, prelude_publish, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "publish", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "define", 3, prelude_define, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "define", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "adoptChildren", 2, prelude_adopt_children, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "adoptChildren", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setHyperlinkFollower", 1, prelude_set_follower, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setHyperlinkFollower", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setFormSubmitter", 1, prelude_set_submitter, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setFormSubmitter", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setFormValidator", 1, prelude_set_validator, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setFormValidator", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setViolationHook", 1, prelude_set_violation_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setViolationHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setRefreshHook", 1, prelude_set_refresh_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setRefreshHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "nonce", 1, prelude_nonce, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "nonce", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setNonce", 2, prelude_set_nonce, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setNonce", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "nodeRect", 1, prelude_node_rect, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "nodeRect", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "paintCandidates", 1, prelude_paint_candidates, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "paintCandidates", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "paintUnchanged", 0, prelude_paint_unchanged, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "paintUnchanged", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "layoutWaiting", 0, prelude_layout_waiting, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "layoutWaiting", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "focus", 2, prelude_focus, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "focus", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "focused", 0, prelude_focused, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "focused", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "hasFocus", 1, prelude_has_focus, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "hasFocus", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "caretRect", 2, prelude_caret_rect, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "caretRect", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "pressExtends", 1, prelude_press_extends, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "pressExtends", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "positionAt", 3, prelude_position_at, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "positionAt", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "textRects", 3, prelude_text_rects, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "textRects", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "rectList", 1, prelude_rect_list, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "rectList", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setPopover", 2, prelude_set_popover, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setPopover", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setCustomState", 3, prelude_set_custom_state, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setCustomState", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "reportAsDocument", 1, prelude_report_as_document, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "reportAsDocument", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setCustomParseHook", 1, prelude_set_custom_parse_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setCustomParseHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setCustomStates", 2, prelude_set_custom_states, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setCustomStates", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "customForms", 0, prelude_custom_forms, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "customForms", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "internalsFlags", 2, prelude_internals_flags, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "internalsFlags", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "internalsForm", 1, prelude_internals_form, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "internalsForm", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "internalsShadow", 1, prelude_internals_shadow, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "internalsShadow", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "internalsLabels", 1, prelude_internals_labels, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "internalsLabels", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "customAttributes", 2, prelude_custom_attributes, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "customAttributes", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "customTree", 3, prelude_custom_tree, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "customTree", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "javascriptURLAllowed", 1, prelude_javascript_url_allowed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "javascriptURLAllowed", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "javascriptURLRun", 1, prelude_javascript_url_run, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "javascriptURLRun", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "importModule", 3, prelude_import_module, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "importModule", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setImportLoader", 1, prelude_set_import_loader, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setImportLoader", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "animationOff", 1, prelude_animation_off, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "animationOff", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "numberExact", 1, prelude_number_exact, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "numberExact", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "animationHeld", 2, prelude_animation_held, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "animationHeld", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "animationElapsed", 2, prelude_animation_elapsed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "animationElapsed", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "animationRoot", 1, prelude_animation_root, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "animationRoot", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssAnimations", 2, prelude_css_animations, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssAnimations", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssAnimationSync", 4, prelude_css_animation_sync, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssAnimationSync", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssAnimationControl", 4, prelude_css_animation_control, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssAnimationControl", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssTimeline", 2, prelude_css_timeline, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssTimeline", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssKeyframeOffset", 4, prelude_css_keyframe_offset, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssKeyframeOffset", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssAnimationTiming", 2, prelude_css_animation_timing, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssAnimationTiming", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssAnimationRange", 4, prelude_css_animation_range, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssAnimationRange", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelinePercent", 1, prelude_timeline_percent, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelinePercent", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssTransitionEndpoints", 3, prelude_css_transition_endpoints, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssTransitionEndpoints", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "transitionChange", 3, prelude_transition_change, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "transitionChange", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cssColor", 1, prelude_css_color, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cssColor", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "scriptAnimation", 13, prelude_script_animation, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "scriptAnimation", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "scriptAnimationTime", 4, prelude_script_animation_time, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "scriptAnimationTime", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "easing", 1, prelude_easing, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "easing", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "ease", 2, prelude_ease, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "ease", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "viewTransitionStyle", 3, prelude_view_transition_style, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "viewTransitionStyle", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "registerProperty", 4, prelude_register_property, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "registerProperty", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "propertyRule", 2, prelude_property_rule, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "propertyRule", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "viewTransitionRule", 2, prelude_view_transition_rule, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "viewTransitionRule", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "paletteRule", 2, prelude_palette_rule, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "paletteRule", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sheetMark", 1, prelude_sheet_mark, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sheetMark", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sheetAdopt", 1, prelude_sheet_adopt, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sheetAdopt", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sheetAdoptedCount", 1, prelude_sheet_adopted_count, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sheetAdoptedCount", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsLoad", 4, prelude_fonts_load, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsLoad", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsDeclare", 3, prelude_fonts_declare, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsDeclare", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsDrop", 2, prelude_fonts_drop, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsDrop", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsState", 3, prelude_fonts_state, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsState", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsList", 1, prelude_fonts_list, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsList", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsDescribe", 2, prelude_fonts_describe, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsDescribe", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsMatching", 3, prelude_fonts_matching, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsMatching", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fontsWatch", 2, prelude_fonts_watch, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fontsWatch", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "ruleInfo", 2, prelude_rule_info, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "ruleInfo", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "highlightsChanged", 1, bind_highlights_changed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "highlightsChanged", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "highlightEntry", 3, bind_highlights_entry, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "highlightEntry", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "highlightRange", 4, bind_highlights_range_given, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "highlightRange", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "surfacePrototype", 1, bind_surface_group_prototype, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "surfacePrototype", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "ruleReplace", 3, prelude_rule_replace, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "ruleReplace", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "importSheet", 2, prelude_import_sheet, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "importSheet", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "importRewrite", 3, prelude_import_rewrite, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "importRewrite", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "mediaQueries", 1, prelude_media_queries, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "mediaQueries", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "containerQueries", 1, prelude_container_queries, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "containerQueries", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sheetMedia", 1, prelude_sheet_media, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sheetMedia", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sheetMediaSet", 2, prelude_sheet_media_set, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sheetMediaSet", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "viewTransition", 2, prelude_view_transition, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "viewTransition", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setFrameProxyMaker", 1, prelude_set_frame_proxy_maker, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setFrameProxyMaker", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameGlobal", 1, prelude_frame_global, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameGlobal", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameHolds", 2, prelude_frame_holds, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameHolds", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameRemote", 1, prelude_frame_remote, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameRemote", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameWindowMade", 1, prelude_frame_window_made, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameWindowMade", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setAttributeNavigator", 1, prelude_set_attribute_navigator, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setAttributeNavigator", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "takeTextDirective", 0, prelude_take_text_directive, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "takeTextDirective", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setTextDirective", 3, prelude_set_text_directive, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setTextDirective", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sameOriginNavigator", 0, prelude_same_origin_navigator, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sameOriginNavigator", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameAttributeNavigate", 2, prelude_frame_attribute_navigate, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameAttributeNavigate", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setPageHook", 1, prelude_set_page_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setPageHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setJointHook", 1, prelude_set_joint_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setJointHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "jointRecord", 2, prelude_joint_record, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "jointRecord", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "jointTraverse", 2, prelude_joint_traverse, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "jointTraverse", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "jointLength", 0, prelude_joint_length, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "jointLength", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "jointGo", 1, prelude_joint_go, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "jointGo", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "jointTraverseTo", 1, prelude_joint_traverse_to, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "jointTraverseTo", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameInside", 2, prelude_frame_inside, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameInside", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "historyAround", 0, prelude_history_around, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "historyAround", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "historyNote", 3, prelude_history_note, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "historyNote", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "historyGo", 1, prelude_history_go, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "historyGo", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "windowPost", 4, prelude_window_post, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "windowPost", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setStorageHook", 1, prelude_set_storage_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setStorageHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "storagePost", 6, prelude_storage_post, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "storagePost", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "windowClosed", 1, prelude_window_closed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "windowClosed", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "windowRelative", 2, prelude_window_relative, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "windowRelative", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "windowOutOfReach", 1, prelude_window_out_of_reach, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "windowOutOfReach", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "windowFrame", 2, prelude_window_frame, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "windowFrame", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameFind", 3, prelude_frame_find, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameFind", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "windowNavigate", 3, prelude_window_navigate, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "windowNavigate", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setWindowWrapper", 1, prelude_set_window_wrapper, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setWindowWrapper", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "download", 2, prelude_download, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "download", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "downloads", 0, prelude_downloads, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "downloads", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "sandboxFlags", 0, prelude_sandbox_flags, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "sandboxFlags", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "navigationEntry", 1, bind_navigation_entry, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "navigationEntry", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "navigationRefusal", 2, bind_navigation_refusal, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "navigationRefusal", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setNavigationActivation", 1, prelude_set_navigation_activation, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setNavigationActivation", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "takeActivation", 1, prelude_take_activation, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "takeActivation", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "activated", 0, prelude_activated, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "activated", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cookieList", 0, bind_cookie_list, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cookieList", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cookieWrite", 1, bind_cookie_write, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cookieWrite", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "openPicker", 1, prelude_open_picker, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "openPicker", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "inputFiles", 1, prelude_input_files, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "inputFiles", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setInputFiles", 4, prelude_set_input_files, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setInputFiles", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "showValidation", 2, prelude_show_validation, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "showValidation", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "crossOriginFrame", 0, prelude_cross_origin_frame, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "crossOriginFrame", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "isOpaque", 0, prelude_is_opaque, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "isOpaque", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameRemoved", 0, prelude_frame_removed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameRemoved", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "callerURL", 0, prelude_caller_url, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "callerURL", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "leavingDocument", 0, prelude_leaving_document, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "leavingDocument", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "askUnload", 1, prelude_ask_unload, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "askUnload", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "hidesURL", 0, prelude_hides_url, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "hidesURL", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "secureContext", 0, prelude_secure_context, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "secureContext", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "origin", 0, prelude_origin, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "origin", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "ownsURL", 1, prelude_owns_url, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "ownsURL", vm_value_cell(function), JS_BUILTIN_METHOD);
	/* The requests a dedicated worker's script is fetched with. */
	if (status == 0)
		status = js_builtin_function(realm, "send", 5, prelude_send, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "send", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cancel", 1, prelude_cancel, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cancel", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = bind_object_url_net_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = js_builtin_function(realm, "setAnimationHook", 1, prelude_set_animation_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setAnimationHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "selectionChanged", 3, prelude_selection_changed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "selectionChanged", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setSelectionHook", 1, prelude_set_selection_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setSelectionHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "compositionChanged", 1, prelude_composition_changed, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "compositionChanged", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setEditingHook", 1, prelude_set_editing_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setEditingHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlRestore", 8, prelude_control_restore, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlRestore", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "removals", 1, prelude_removals, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "removals", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setTransitionHook", 1, prelude_set_transition_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setTransitionHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "animationTick", 0, prelude_animation_tick, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "animationTick", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameTime", 0, prelude_frame_time, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameTime", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "animationCatchUp", 0, prelude_animation_catch_up, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "animationCatchUp", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineTime", 0, prelude_timeline_time, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineTime", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelinesEnabled", 0, prelude_timelines_enabled, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelinesEnabled", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineMeasure", 6, prelude_timeline_measure, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineMeasure", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineLength", 5, prelude_timeline_length, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineLength", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "parseRange", 1, prelude_timeline_range_text, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "parseRange", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineScroll", 2, prelude_timeline_scroll, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineScroll", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineSource", 1, prelude_timeline_source, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineSource", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineLive", 1, prelude_timeline_live, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineLive", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setTimelineHook", 1, prelude_set_timeline_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setTimelineHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineCount", 1, prelude_timeline_count, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineCount", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineInsetValid", 1, prelude_timeline_inset_valid, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineInsetValid", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "timelineUnit", 2, prelude_timeline_unit, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "timelineUnit", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setTransitionLive", 1, prelude_set_transition_live, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setTransitionLive", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "transitionSeen", 2, prelude_transition_seen, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "transitionSeen", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "mediaMatches", 1, prelude_media_matches, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "mediaMatches", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setMediaQueryHook", 1, prelude_set_media_query_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setMediaQueryHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setCookieHook", 1, prelude_set_cookie_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setCookieHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setSvgStringHook", 1, prelude_set_svg_string_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setSvgStringHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cookieWatch", 1, prelude_cookie_watch, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cookieWatch", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cookieChanges", 0, bind_cookie_changes, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cookieChanges", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setViewportHook", 1, prelude_set_viewport_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setViewportHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setFullscreenHook", 1, prelude_set_fullscreen_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setFullscreenHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fullscreenEnabled", 0, prelude_fullscreen_enabled, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fullscreenEnabled", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "askFullscreen", 1, prelude_ask_fullscreen, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "askFullscreen", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setFullscreen", 2, prelude_set_fullscreen, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setFullscreen", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fullscreenLeaveFrame", 1, prelude_fullscreen_leave_frame, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fullscreenLeaveFrame", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setCloseHook", 1, prelude_set_close_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setCloseHook", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setCloseNeeds", 1, prelude_set_close_needs, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setCloseNeeds", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "activationStamp", 0, prelude_activation_stamp, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "activationStamp", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "isConstructor", 1, prelude_is_constructor, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "isConstructor", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "ariaElements", 2, bind_aria_elements, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "ariaElements", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "ariaSetElements", 3, bind_aria_set_elements, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "ariaSetElements", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fullscreenNote", 0, prelude_fullscreen_note, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fullscreenNote", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "viewportExact", 0, prelude_viewport_exact, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "viewportExact", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "frameHold", 1, prelude_frame_hold, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "frameHold", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "renderingHold", 1, prelude_rendering_hold, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "renderingHold", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "renderingEnd", 1, prelude_rendering_end, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "renderingEnd", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "viewTransitionActive", 2, prelude_view_transition_active, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "viewTransitionActive", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "viewTransitionPseudoName", 2, prelude_view_transition_pseudo_name, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "viewTransitionPseudoName", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "viewTransitionKeyframes", 2, prelude_view_transition_keyframes, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "viewTransitionKeyframes", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "entryListBusy", 1, prelude_entry_list_busy, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "entryListBusy", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "initMessage", 9, bind_event_init_message, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "initMessage", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "formCharset", 1, prelude_form_charset, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "formCharset", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "requestSubmit", 2, prelude_request_submit, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "requestSubmit", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "resetForm", 1, prelude_reset_form, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "resetForm", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = bind_media_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_object_url_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_mse_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_canvas_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_image_bitmap_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_webauthn_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_lock_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_scheduler_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_streams_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_clipboard_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_port_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_worker_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_navigator_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_implementation_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = prelude_callback_natives(realm, vm_object_of(natives));
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = prelude_run(window, prelude_source, sizeof(prelude_source) / sizeof(prelude_source[0]), natives);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The network objects (fetch, XMLHttpRequest, Headers, ...) over a few natives. */
	natives = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (natives == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	status = js_builtin_function(realm, "send", 5, prelude_send, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "send", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "cancel", 1, prelude_cancel, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "cancel", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = bind_worker_base_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_socket_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = js_builtin_function(realm, "hasListeners", 1, prelude_has_listeners, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "hasListeners", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "setWasmSource", 1, prelude_set_wasm_source, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "setWasmSource", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "syncGet", 1, prelude_sync_get, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "syncGet", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "eventSources", 1, prelude_event_sources, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "eventSources", vm_value_cell(function), JS_BUILTIN_METHOD);
	/* The error of a request a policy refused, as the request's callback gets it. */
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "refusedError", vm_value_int32(EACCES), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = js_builtin_function(realm, "syncSend", 4, prelude_sync_send, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "syncSend", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "headerLine", 2, prelude_header_line, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "headerLine", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "encode", 1, prelude_encode, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "encode", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "decode", 1, prelude_decode, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "decode", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "decodeText", 3, prelude_decode_text, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "decodeText", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "integrityMatches", 2, prelude_integrity_matches, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "integrityMatches", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fire", 3, prelude_fire, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fire", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "controlDisabled", 1, prelude_control_disabled, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "controlDisabled", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "ownsURL", 1, prelude_owns_url, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "ownsURL", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "fireFormData", 2, prelude_fire_form_data, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "fireFormData", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "entryListBusy", 1, prelude_entry_list_busy, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "entryListBusy", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "textareaWrapValue", 1, prelude_textarea_wrap_value, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "textareaWrapValue", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives), "shared", shared, JS_BUILTIN_METHOD);
	if (status == 0)
		status = bind_object_url_net_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = bind_implementation_natives(realm, vm_object_of(natives));
	if (status == 0)
		status = prelude_callback_natives(realm, vm_object_of(natives));
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = prelude_run(window, prelude_net_source, sizeof(prelude_net_source) / sizeof(prelude_net_source[0]), natives);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Calls the editing hook for a host; *called is 0 without a hook, and after one that threw (which is reported). */
static int
prelude_editing_call(
	struct bind_window *window,
	struct dom_node *host,
	int what,
	int kind,
	vm_value data,
	vm_value extra,
	vm_value *returned,
	int *called)
{
	vm_value arguments[5];
	size_t mark;
	size_t slot;
	int status;

	/* Without the prelude's hook there is nothing to edit. */
	*called = 0;
	if (window == NULL || window->detached || window->editing_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 5U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 5U);
	vm_pin_argument(window->realm->heap, &data);
	vm_pin_argument(window->realm->heap, &extra);

	/* The host and what is asked of it. */
	arguments[0] = vm_value_int32(what);
	status = bind_wrap(window, host, &arguments[1]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[2] = vm_value_int32(kind);
	arguments[3] = data;
	arguments[4] = extra;

	/* The hook (one that threw is reported and does nothing). */
	status = vm_call(window->realm, vm_value_cell(window->editing_hook), VM_VALUE_UNDEFINED, arguments, 5U, returned);
	if (status != 0) {
		status = bind_callback_status(window, status, "the editing");
		return vm_pin_return(window->realm->heap, mark, status);
	}
	*called = 1;

	/* Succeeded: the hook answered. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Asks the editing hook for a range of an edit, into *range (left alone without one). */
static int
prelude_editing_range(
	struct bind_window *window,
	struct dom_node *host,
	int what,
	int kind,
	vm_value data,
	vm_value extra,
	struct vm_cell **range)
{
	vm_value returned;
	int called;
	int object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(host->document->heap);
	vm_pin_local(host->document->heap, &returned);

	/* The hook's answer. */
	status = prelude_editing_call(window, host, what, kind, data, extra, &returned, &called);
	if (status != 0)
		return vm_pin_return(host->document->heap, mark, status);
	*range = NULL;
	if (!called)
		return vm_pin_return(host->document->heap, mark, 0);
	object = vm_value_is_object(returned);
	if (object)
		*range = &vm_object_of(returned)->cell;

	/* Succeeded: the range, if there is one. */
	return vm_pin_return(host->document->heap, mark, 0);
}
