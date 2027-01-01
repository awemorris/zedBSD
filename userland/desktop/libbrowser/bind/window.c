/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window: the realm's global object made into the page's window, the
 * interface objects made from their tables, the console, queueMicrotask,
 * running a script and a microtask checkpoint with their errors reported
 * to the console, and the helpers the interfaces share.
 */

#include "bind/internal.h"
#include "bind/webauthn-core.h"
#include "bind/webgl.h"
#include "bind/webgpu.h"
#include "html/html.h"
#include "css/css.h"
#include "js/builtin.h"
#include "js/prepare.h"
#include "net/net.h"
#include "base/os-error.h"
#include "base/stats.h"
#include "base/os-time.h"
#include "base/os-file.h"
#include "userland/desktop/portable.h"
#include "webaudio/seat.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest console line kept for one call, in bytes (the rest is cut). */
#define WINDOW_CONSOLE_MAX	(64U * 1024U)

/* How a classic script reached the window: only a diagnostic name, which gives its functions no source metadata. */
#define WINDOW_SCRIPT_UNKNOWN	0

/* A script of the document itself, whose errors are the page's to see. */
#define WINDOW_SCRIPT_INLINE	1

/* A script fetched from a URL, whose errors are muted unless the URL is of the document's origin. */
#define WINDOW_SCRIPT_EXTERNAL	2

/* How far each read of a clock that leaps to the timers moves it past the last read, in milliseconds. */
#define WINDOW_CLOCK_STEP	0.005

/* The nanoseconds in the finest step a script reads of the time: a tenth of a millisecond. */
#define WINDOW_CLOCK_GRAIN_NS	100000U

static int window_visibility_update(struct bind_window *window, int leaving);
static int window_stop_loading(struct bind_window *window, unsigned depth);
static struct bind_window *window_top(struct bind_window *window);
static int window_fire_svg_loads(struct bind_window *window);
static double window_date_clock(struct vm_realm *realm);
static int window_queue_microtask(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_message_transfer(struct vm_realm *realm, const vm_value *args, unsigned count, vm_value *list);
static int window_message_needs_copy(struct vm_realm *realm, vm_value value, vm_value list, int *needs);
static int window_message_ports(struct vm_realm *realm, struct vm_realm *home, vm_value list, vm_value *ports);
static int window_message_write(struct vm_realm *realm, struct bind_window *sender, vm_value value, vm_value list, struct bind_tape *tape, int *kept);
static int window_post_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_inner_width(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_inner_height(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_named_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int window_named_hidden(const struct vm_object *global, vm_value key);
static int window_frame_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int window_frame_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_frame_named_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_index_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int window_index_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int window_prevent_extensions(struct vm_object *object, int *allowed);
static int window_make_replaceable(struct vm_realm *realm, const char *name);

/*
 * Window's frames by index and the named elements and frames of the document (unenumerable) are virtual own properties; as the WindowProxy
 * does, the window refuses to define any array index, to delete the index of a frame it has and to prevent extensions.
 */
static const struct vm_native_operations window_named_native = {
	window_named_get_own, window_frame_keys, window_index_define, window_index_delete, window_prevent_extensions, NULL, NULL
};

/*
 * The attributes of the Window interface, which the global object has.  The table is constant for the
 * life of the program.
 */
static const struct bind_attribute window_attributes[] = {
	{ "parent", bind_frame_parent, NULL },
	{ "top", bind_frame_top, NULL },
	{ "frames", bind_frame_self, NULL },
	{ "closed", bind_frame_closed, NULL },
	{ "frameElement", bind_frame_element, NULL },
	{ "innerWidth", window_inner_width, NULL },
	{ "innerHeight", window_inner_height, NULL },
	{ "scrollX", bind_window_scroll_x, NULL },
	{ "scrollY", bind_window_scroll_y, NULL },
	{ "pageXOffset", bind_window_scroll_x, NULL },
	{ "pageYOffset", bind_window_scroll_y, NULL },
	{ "localStorage", bind_local_storage, NULL },
	{ "sessionStorage", bind_session_storage, NULL },
	{ "status", bind_window_status_get, bind_window_status_set },
	{ "event", bind_window_event_get, bind_window_event_set },
	{ "styleMedia", bind_window_style_media, NULL },
	{ "crossOriginIsolated", bind_window_cross_origin_isolated, NULL },
	{ "originAgentCluster", bind_window_origin_agent_cluster, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The [Replaceable] attributes of Window whose getters are defined without a setter (the table above, the environment and
 * the prelude): the window gives each the setter that replaces it.  The list is constant for the life of the program.
 */
static const char *const window_replaceable_names[] = {
	"parent", "frames", "length", "origin", "navigation", "innerWidth", "innerHeight", "scrollX", "scrollY", "pageXOffset",
	"pageYOffset", "visualViewport", "outerWidth", "outerHeight", "devicePixelRatio", "scheduler"
};

/*
 * The operations of the Window interface, which the global object has: the timers and queueMicrotask.
 * The table is constant for the life of the program.
 */
static const struct bind_operation window_operations[] = {
	{ "setTimeout", 1, bind_set_timeout },
	{ "setInterval", 1, bind_set_interval },
	{ "clearTimeout", 0, bind_clear_timer },
	{ "clearInterval", 0, bind_clear_timer },
	{ "requestAnimationFrame", 1, bind_request_animation_frame },
	{ "cancelAnimationFrame", 1, bind_cancel_animation_frame },
	{ "queueMicrotask", 1, window_queue_microtask },
	{ "postMessage", 1, window_post_message },
	{ "getComputedStyle", 1, bind_get_computed_style },
	{ "scrollTo", 0, bind_window_scroll_to },
	{ "scroll", 0, bind_window_scroll_to },
	{ "scrollBy", 0, bind_window_scroll_by },
	{ "alert", 0, bind_window_ignore },
	{ "confirm", 0, bind_window_confirm },
	{ "prompt", 0, bind_window_prompt },
	{ "print", 0, bind_window_ignore },
	{ "captureEvents", 0, bind_window_ignore },
	{ "releaseEvents", 0, bind_window_ignore },
	{ "moveBy", 2, bind_window_move_by },
	{ "moveTo", 2, bind_window_move_to },
	{ "resizeBy", 2, bind_window_resize_by },
	{ "resizeTo", 2, bind_window_resize_to },
	{ "reportError", 1, bind_window_report_error },
	{ "webkitRequestAnimationFrame", 1, bind_request_animation_frame },
	{ "webkitCancelAnimationFrame", 1, bind_cancel_animation_frame },
	{ NULL, 0, NULL }
};

/*
 * The constants of the Window interface: the values of the storage types of a retired file system API, which its
 * interface object and its prototype still have.  The table is constant for the life of the program.
 */
static const struct bind_constant window_constants[] = {
	{ "TEMPORARY", 0 },
	{ "PERSISTENT", 1 },
	{ NULL, 0 }
};

/*
 * The Window interface, whose prototype the global object gets.
 */
const struct bind_interface bind_window_interface = {
	"Window", BIND_EVENT_TARGET, 0, NULL, window_attributes, window_operations, window_constants
};

/*
 * The interface tables in the order of enum bind_interface_index.  The
 * table is constant for the life of the program.
 */
static const struct bind_interface *const window_interfaces[BIND_INTERFACES] = {
	&bind_event_target_interface,
	&bind_node_interface,
	&bind_character_data_interface,
	&bind_text_interface,
	&bind_cdata_interface,
	&bind_pi_interface,
	&bind_comment_interface,
	&bind_document_interface,
	&bind_xml_document_interface,
	&bind_dom_implementation_interface,
	&bind_document_type_interface,
	&bind_document_fragment_interface,
	&bind_element_interface,
	&bind_html_element_interface,
	&bind_html_details_element_interface,
	&bind_window_interface,
	&bind_event_interface,
	&bind_ui_event_interface,
	&bind_mouse_event_interface,
	&bind_custom_event_interface,
	&bind_message_event_interface,
	&bind_keyboard_event_interface,
	&bind_focus_event_interface,
	&bind_wheel_event_interface,
	&bind_pointer_event_interface,
	&bind_navigator_interface,
	&bind_screen_interface,
	&bind_performance_interface,
	&bind_location_interface,
	&bind_html_image_element_interface,
	&bind_html_script_element_interface,
	&bind_dom_token_list_interface,
	&bind_dom_string_map_interface,
	&bind_dom_rect_interface,
	&bind_css_style_declaration_interface,
	&bind_text_encoder_interface,
	&bind_text_decoder_interface,
	&bind_storage_interface,
	&bind_html_template_element_interface,
	&bind_dom_exception_interface,
	&bind_html_iframe_element_interface,
	&bind_html_button_element_interface,
	&bind_html_label_element_interface,
	&bind_html_meta_element_interface,
	&bind_html_link_element_interface,
	&bind_html_object_element_interface,
	&bind_tree_walker_interface,
	&bind_node_iterator_interface,
	&bind_html_collection_interface,
	&bind_html_form_element_interface,
	&bind_html_form_controls_collection_interface,
	&bind_node_list_interface,
	&bind_radio_node_list_interface,
	&bind_html_input_element_interface,
	&bind_submit_event_interface,
	&bind_html_table_element_interface,
	&bind_html_table_section_element_interface,
	&bind_html_table_row_element_interface,
	&bind_html_table_caption_element_interface,
	&bind_html_select_element_interface,
	&bind_html_option_element_interface,
	&bind_html_opt_group_element_interface,
	&bind_html_options_collection_interface,
	&bind_abstract_range_interface,
	&bind_range_interface,
	&bind_html_style_element_interface,
	&bind_style_sheet_interface,
	&bind_css_style_sheet_interface,
	&bind_style_sheet_list_interface,
	&bind_css_rule_list_interface,
	&bind_svg_element_interface,
	&bind_svg_graphics_element_interface,
	&bind_svg_text_content_element_interface,
	&bind_svg_text_positioning_element_interface,
	&bind_svg_text_element_interface,
	&bind_svg_tspan_element_interface,
	&bind_svg_text_path_element_interface,
	&bind_svg_geometry_element_interface,
	&bind_svg_rect_element_interface,
	&bind_svg_animated_length_interface,
	&bind_svg_length_interface,
	&bind_svg_a_element_interface,
	&bind_svg_use_element_interface,
	&bind_svg_image_element_interface,
	&bind_svg_style_element_interface,
	&bind_html_media_element_interface,
	&bind_html_video_element_interface,
	&bind_html_audio_element_interface,
	&bind_html_text_area_element_interface,
	&bind_performance_entry_interface,
	&bind_performance_mark_interface,
	&bind_performance_paint_timing_interface,
	&bind_performance_observer_interface,
	&bind_performance_observer_entry_list_interface,
	&bind_html_dialog_element_interface,
	&bind_html_canvas_element_interface,
	&bind_error_event_interface,
	&bind_shadow_root_interface,
	&bind_html_anchor_element_interface,
	&bind_html_area_element_interface,
	&bind_html_base_element_interface,
	&bind_html_body_element_interface,
	&bind_html_br_element_interface,
	&bind_html_data_element_interface,
	&bind_html_data_list_element_interface,
	&bind_html_directory_element_interface,
	&bind_html_div_element_interface,
	&bind_html_dlist_element_interface,
	&bind_html_embed_element_interface,
	&bind_html_field_set_element_interface,
	&bind_html_font_element_interface,
	&bind_html_frame_element_interface,
	&bind_html_frame_set_element_interface,
	&bind_html_head_element_interface,
	&bind_html_heading_element_interface,
	&bind_html_hr_element_interface,
	&bind_html_html_element_interface,
	&bind_html_legend_element_interface,
	&bind_html_li_element_interface,
	&bind_html_map_element_interface,
	&bind_html_marquee_element_interface,
	&bind_html_menu_element_interface,
	&bind_html_meter_element_interface,
	&bind_html_mod_element_interface,
	&bind_html_olist_element_interface,
	&bind_html_output_element_interface,
	&bind_html_paragraph_element_interface,
	&bind_html_param_element_interface,
	&bind_html_picture_element_interface,
	&bind_html_pre_element_interface,
	&bind_html_progress_element_interface,
	&bind_html_quote_element_interface,
	&bind_html_slot_element_interface,
	&bind_html_source_element_interface,
	&bind_html_span_element_interface,
	&bind_html_table_cell_element_interface,
	&bind_html_table_col_element_interface,
	&bind_html_time_element_interface,
	&bind_html_title_element_interface,
	&bind_html_track_element_interface,
	&bind_html_ulist_element_interface,
	&bind_html_unknown_element_interface,
	&bind_page_transition_event_interface,
	&bind_html_document_interface,
	&bind_attr_interface,
	&bind_named_node_map_interface,
	&bind_mutation_observer_interface,
	&bind_mutation_record_interface,
	&bind_intersection_observer_interface,
	&bind_resize_observer_interface,
	&bind_intersection_observer_entry_interface,
	&bind_resize_observer_entry_interface,
	&bind_resize_observer_size_interface,
	&bind_canvas_rendering_context_2d_interface,
	&bind_canvas_gradient_interface,
	&bind_canvas_pattern_interface,
	&bind_mathml_element_interface,
	&bind_html_all_collection_interface,
	&bind_dom_rect_list_interface,
	&bind_path_2d_interface,
	&bind_offscreen_canvas_interface,
	&bind_offscreen_canvas_rendering_context_2d_interface,
	&bind_image_bitmap_interface,
	&bind_image_bitmap_rendering_context_interface
};

static int window_script_run(struct vm_cover cover, struct bind_window *window, const uint16_t *source, size_t length, struct js_prepared *prepared, const char *name, int kind, int trusted, int disclosure, uint32_t line, uint32_t column,
    struct wb_units *made, int *string);
static int window_script_classic(struct vm_cover cover, struct bind_window *window, const uint16_t *source, size_t length, const char *name, int known_inline, int trusted, uint32_t line, uint32_t column, struct wb_units *made, int *string);
static int window_checkpoint_run(struct vm_cover cover, struct bind_window *window);
static int window_jobs_run(struct vm_cover cover, struct bind_window *window);
#if VM_HEAP_NEW
static void window_callback_end(struct vm_cover cover, struct bind_window *window);
#endif
static int window_run_source(struct vm_cover cover, struct bind_window *window, const uint16_t *source, size_t length, struct js_prepared *prepared, int kind, const char *url, int trusted, int disclosure, uint32_t line, uint32_t column, vm_value *completion);
static int window_throw_syntax(struct vm_realm *realm, const struct js_syntax_error *syntax, vm_value metadata);
static int window_document_base(struct bind_window *window, struct vm_string **base);
static int window_script_muted(struct bind_window *window, const char *url, int disclosure);
static struct vm_cell *window_exception_cell(vm_value value);
static int window_report_event(struct bind_window *window, vm_value exception, vm_value source, const struct wb_buffer *message, uint32_t line, uint32_t column, int *canceled);
static int window_make_interface(struct bind_window *window, int index, const vm_value *constructors);
static int window_define_globals(struct bind_window *window);
static int window_make_console(struct bind_window *window);
static int window_console_write(struct vm_realm *realm, int level, const vm_value *args, unsigned count, vm_value *result);
static int window_console_log(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_console_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_console_warn(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_console_error(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_console_debug(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int window_deliver_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void window_report_job(struct vm_realm *realm, vm_value exception, void *context);
static void window_rejections_ready(struct vm_realm *realm);
static int window_notify_rejections(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void window_take_notice(struct vm_realm *realm, struct vm_rejection *record);
static int window_notify_unhandled(struct bind_window *window, const struct vm_rejection *record);
static int window_notify_handled(struct bind_window *window, const struct vm_rejection *record);
static struct bind_window *window_rejection_target(struct bind_window *window, uint32_t number);
static int window_rejection_fire(struct bind_window *window, const char *type, int cancelable, vm_value promise, vm_value reason, int *canceled);
static void window_rejection_console(struct bind_window *window, vm_value reason, const struct vm_rejection *record);
static void window_report_job_failure(struct vm_realm *realm, int status, void *context);
static void window_report_internal(struct bind_window *window, int status, const char *name);
static void window_report_stop(struct bind_window *window, int status);
static void window_report_exception(struct bind_window *window, vm_value exception);
static void window_report_stop(struct bind_window *window, int status);
static void window_trace(struct vm_heap *heap, void *context);
static void window_release(void *context);
static void window_unlist(struct bind_window *window);

/*
 * Tells whether a frame's document may be in a secure context for its own part (its parent's is another): its origin's
 * URL is trustworthy, or, for one a sandbox gave an opaque origin, the URL it was read from (an about: one is its parent's).
 */
static int
window_frame_trustworthy(
	const struct bind_window *window)
{
	struct wb_buffer text;
	struct net_url url;
	int trustworthy;
	int error;

	if (window->origin.kind == BIND_ORIGIN_FILE || window->document->resource_url == NULL)
		return 1;
	wb_buffer_init(&text);
	memset(&url, 0, sizeof(url));
	if (window->origin.kind == BIND_ORIGIN_TUPLE)
		error = wb_buffer_append_string(&text, window->origin.text);
	else
		error = vm_string_to_utf8(window->document->resource_url, &text);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, NULL, &url);

	/* What cannot be read is not trusted. */
	trustworthy = error == 0 && (strcmp(url.scheme, "about") == 0 || webauthn_secure_context(url.scheme, url.host != NULL ? url.host : ""));
	net_url_release(&url);
	wb_buffer_release(&text);
	return trustworthy;
}

/*
 * Makes a realm's global object the window of a document: the interfaces,
 * the window's properties, the console and the timers.
 *
 * The realm must have its built-ins.  The window keeps the host's
 * callbacks; the realm and the document must outlive it.
 */
int
bind_window_create(
	struct vm_realm *realm,
	struct dom_document *document,
	const struct bind_host *host,
	struct bind_window **window)
{
	/* The number the window made last has; no two windows of the process share one. */
	static uint64_t last_number;
	struct bind_window *made;
	struct bind_window *parent;
	int error;

	/*
	 * Collectible hosts cannot leave asynchronous callbacks in the embedder:
	 * one that makes requests must cancel them, which the window does as it
	 * is retired (bind_window_detach), before it can be collected.
	 */
	*window = NULL;
	if (realm->managed && host->request != NULL && host->request_cancel == NULL)
		return ENOTSUP;

	/* A managed realm and document belong to exactly one live window. */
	if (realm->managed && realm->host != NULL)
		return EINVAL;
	if (realm->managed && document->context != NULL)
		return EINVAL;

	/* Allocates the window's record before publishing any host state. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Its realm, document and host, a time of zero and the state of a document being parsed. */
	made->realm = realm;
	made->document = document;
	made->host = *host;
	made->frame = host->frame;

	/* A frame's document has the sandbox of its iframe (as it was at the insertion that loaded its blank document) and the flags of its parent's document. */
	if (host->frame != NULL) {
		made->sandbox = bind_frame_sandbox_made(host->frame);
		parent = host->frame->node.document->view;

		/* A parent that has no window is not known to be unsandboxed: nothing is allowed then. */
		if (parent != NULL)
			made->sandbox |= parent->sandbox;
		else
			made->sandbox = BIND_SANDBOX_ALL;
	}
	/* Until its document's origin is told (bind_window_set_origin), it has one of its own that no one shares; a sandbox without allow-same-origin says so at once. */
	bind_origin_opaque(&made->origin);
	made->number = portable_atomic_add_fetch(&last_number, 1, PORTABLE_RELAXED);
	made->opaque = (made->sandbox & BIND_SANDBOX_ORIGIN) != 0;

	/* An origin the host decided is the window's before its script can run. */
	if (host->origin != NULL)
		bind_window_set_origin(made, host->origin);
	made->host.origin = NULL;

	/* The features the permissions policy gives it: a top-level document's are all, a frame's those its iframe gives. */
	made->permissions = BIND_PERMISSIONS_ALL;
	if (host->frame != NULL) {
		error = bind_frame_permissions(host->frame, &made->origin, &made->permissions);
		if (error != 0) {
			free(made);
			return error;
		}
	}

	/* A string made into code, and bytes compiled as a WebAssembly module, are checked against the document's Content-Security-Policies. */
	realm->compile_strings = bind_csp_compile_strings;
	realm->compile_wasm = bind_csp_compile_wasm;
#if VM_HEAP_NEW
	/* A large module is compiled away from the realm's thread, and the page's rounds end it. */
	realm->compile_wasm_later = bind_wasm_later;
#endif
	realm->code_like = bind_trusted_code;
	realm->host_clock = window_date_clock;
	made->next_timer_id = 1;
	made->next_own_timer_id = 1;
	made->next_animation_id = 1;
	made->next_own_animation_id = 1;
	made->reveal_due = 1;
	made->device_scale = 1.0;
	made->ready_state = "loading";
	wb_vector_init(&made->timers, sizeof(struct bind_timer));
	wb_vector_init(&made->tasks, sizeof(struct bind_task));
	wb_vector_init(&made->registered_sheets, sizeof(struct css_sheet *));
	wb_vector_init(&made->shared_sheets, sizeof(struct bind_shared_sheet));
	wb_vector_init(&made->port_carried, sizeof(uint64_t));
	wb_vector_init(&made->bytes_carried, sizeof(struct bind_tape_item));
	wb_vector_init(&made->frame_callbacks, sizeof(struct bind_timer));
	wb_vector_init(&made->layout_pending, sizeof(struct vm_cell *));
	wb_vector_init(&made->fullscreen_elements, sizeof(struct vm_cell *));
	wb_vector_init(&made->layout_serving, sizeof(struct vm_cell *));
	wb_vector_init(&made->scroll_pending, sizeof(struct bind_scroll_pending));

	/* Lets the heap see the cells the window holds. */
	error = vm_heap_add_tracer(realm->heap, window_trace, made);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The natives find the window through the realm. */
	realm->host = made;

	/* The window takes its realm's rejections in a task of its own; its number tells it from the heap's other windows. */
	realm->rejections_ready = window_rejections_ready;
	made->rejection_number = vm_heap_rejection_number(realm->heap);

	/* The interfaces and the window's own properties. */
	error = bind_window_install(made);
	if (error != 0) {
		bind_window_destroy(made);
		return error;
	}

	/* A frame's document is not in a secure context when its parent's is not, or its own origin is not trustworthy. */
	if (host->frame != NULL && parent != NULL && (parent->insecure || !window_frame_trustworthy(made))) {
		error = bind_window_set_insecure(made);
		if (error != 0) {
			bind_window_destroy(made);
			return error;
		}
	}

	/* The notification a slot's change queues is made now, as no VM cell may be made when a slot changes. */
	error = bind_mutation_prepare(made);
	if (error != 0) {
		bind_window_destroy(made);
		return error;
	}

	/* Transfers permanent tracing to the collectible realm only after install; the page's own window stays the page's until it retires it. */
	if (realm->managed) {
		if (host->frame != NULL)
			made->owned = 1;
		realm->host_trace = window_trace;
		realm->host_release = window_release;
		document->context = &realm->cell;
		vm_heap_remove_tracer(realm->heap, window_trace, made);
	}

	/* Puts the window on the host's list, from which it goes as it is freed. */
	if (host->windows != NULL) {
		made->list_next = *host->windows;
		made->list_link = host->windows;
		if (made->list_next != NULL)
			made->list_next->list_link = &made->list_next;
		*host->windows = made;
	}

	/* Installs opaque Document view/removal hooks after complete construction. */
	bind_frames_attach(made);

	/* Succeeded: the global object is the document's window. */
	*window = made;
	return 0;
}

/* Where a member only a secure context has is: the global object, a BIND_ interface's prototype, or a surface interface's (by its name). */
#define WINDOW_SECURE_GLOBAL (-1)
#define WINDOW_SECURE_SURFACE (-2)

/* The members of [SecureContext] that a window has, and where. */
static const struct {
	int interface;
	const char *surface;
	const char *name;
} window_secure_members[] = {
	{ WINDOW_SECURE_GLOBAL, NULL, "onpointerrawupdate" },
	{ BIND_DOCUMENT, NULL, "onpointerrawupdate" },
	{ BIND_HTML_ELEMENT, NULL, "onpointerrawupdate" },
	{ BIND_SVG_ELEMENT, NULL, "onpointerrawupdate" },
	{ BIND_MATHML_ELEMENT, NULL, "onpointerrawupdate" },
	{ BIND_POINTER_EVENT, NULL, "getCoalescedEvents" },
	{ BIND_NAVIGATOR, NULL, "credentials" },
	{ BIND_NAVIGATOR, NULL, "deviceMemory" },
	{ BIND_NAVIGATOR, NULL, "locks" },
	{ BIND_NAVIGATOR, NULL, "userAgentData" },
	{ WINDOW_SECURE_SURFACE, "Crypto", "subtle" },
	{ WINDOW_SECURE_SURFACE, "Crypto", "randomUUID" },
	{ WINDOW_SECURE_SURFACE, "BaseAudioContext", "audioWorklet" },
	{ WINDOW_SECURE_GLOBAL, NULL, "AudioWorklet" },
	{ WINDOW_SECURE_GLOBAL, NULL, "AudioWorkletNode" },
	{ WINDOW_SECURE_GLOBAL, NULL, "Worklet" },
	{ WINDOW_SECURE_GLOBAL, NULL, "ClipboardItem" },
	{ WINDOW_SECURE_GLOBAL, NULL, "cookieStore" },
	{ WINDOW_SECURE_GLOBAL, NULL, "CookieStore" },
	{ WINDOW_SECURE_GLOBAL, NULL, "CookieChangeEvent" },
	{ WINDOW_SECURE_GLOBAL, NULL, "CryptoKey" },
	{ WINDOW_SECURE_GLOBAL, NULL, "Lock" },
	{ WINDOW_SECURE_GLOBAL, NULL, "LockManager" },
	{ WINDOW_SECURE_GLOBAL, NULL, "SubtleCrypto" },
	{ WINDOW_SECURE_GLOBAL, NULL, "Credential" },
	{ WINDOW_SECURE_GLOBAL, NULL, "CredentialsContainer" },
	{ WINDOW_SECURE_GLOBAL, NULL, "PublicKeyCredential" },
	{ WINDOW_SECURE_GLOBAL, NULL, "AuthenticatorResponse" },
	{ WINDOW_SECURE_GLOBAL, NULL, "AuthenticatorAttestationResponse" },
	{ WINDOW_SECURE_GLOBAL, NULL, "AuthenticatorAssertionResponse" }
};

/*
 * Takes away from a window whose document is not in a secure context the members only one has ([SecureContext]).
 * It is called once its document's URL is known, before its first script runs; a second call does nothing.
 */
int
bind_window_set_insecure(
	struct bind_window *window)
{
	struct vm_object *object;
	uint32_t number;
	vm_value key;
	size_t index;
	int deleted;
	int error;

	/* Taken away once. */
	if (window->insecure)
		return 0;
	window->insecure = 1;

	/* Each member, from where it is (a surface interface that is not made yet is made). */
	for (index = 0; index < sizeof(window_secure_members) / sizeof(window_secure_members[0]); index++) {
		if (window_secure_members[index].interface == WINDOW_SECURE_GLOBAL) {
			object = window->realm->global;
		} else if (window_secure_members[index].interface == WINDOW_SECURE_SURFACE) {
			error = bind_surface_number(window_secure_members[index].surface, &number);
			if (error == 0)
				error = bind_surface_prototype(window, number, &object);
			if (error != 0)
				return error;
		} else {
			object = window->prototypes[window_secure_members[index].interface];
		}
		key = vm_key_from_ascii(window->realm->heap, window_secure_members[index].name);
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		error = vm_object_delete(window->realm->heap, object, key, &deleted);
		if (error != 0)
			return error;
	}

	/* WebGPU's names go too (bind/webgpu.c). */
	error = bind_webgpu_hide(window);
	if (error != 0)
		return error;

	/* Succeeded: what only a secure context has is gone. */
	return 0;
}

/*
 * Adds sandboxing flags to a window's: those its document's response sets (the sandbox directive of its
 * Content-Security-Policy), on top of its frame's.  It is called before the document's first script runs; what
 * the flags take away is looked up when it is asked for (a document of an opaque origin has no cookies and no storage).
 */
void
bind_window_sandbox_add(
	struct bind_window *window,
	unsigned flags)
{
	struct bind_origin origin;

	window->sandbox |= flags & BIND_SANDBOX_ALL;

	/* A document without allow-same-origin has an origin of its own, apart from the one its URL names. */
	if ((window->sandbox & BIND_SANDBOX_ORIGIN) != 0 && (flags & BIND_SANDBOX_ORIGIN) != 0) {
		bind_origin_opaque(&origin);
		bind_window_set_origin(window, &origin);
	}
}

/*
 * Destroys a window's record (its objects are left to the collector).
 */
void
bind_window_destroy(
	struct bind_window *window)
{
	/* A missing window has no resources; owned windows are finalized by GC. */
	if (window == NULL || window->owned)
		return;

	/* Ends the workers the window owns while the embedder still answers for it. */
	bind_worker_forget(window);

	/* Retires child contexts while the primary Document cells are still live. */
	bind_frames_release(window);

	/* Releases the explicitly owned primary record. */
	window_release(window);

	/* Succeeded: the primary host no longer retains any cells. */
	return;
}

/*
 * Cancels a detached context's queued work while keeping saved objects usable.
 */
void
bind_window_detach(
	struct bind_window *window)
{
	/* Repeated retirement must not free state twice. */
	if (window == NULL || window->detached)
		return;

	/* A document that held or asked for full screen gives it up in the documents around it. */
	bind_window_fullscreen_gone(window);

	/* Detached contexts no longer deliver tasks, jobs or observer callbacks. */
	window->detached = 1;
	window->planned_form = 0;
	window->canvas_noted = NULL;
	bind_frames_detach(window);

	/* Its transitions and animations hold pointers to its elements: they go while those are still alive. */
	bind_window_motions_release(window);

	/* A PDF's viewer lets its reader go now, not only when its document is collected. */
	if (window->document != NULL && window->document->pdf_release != NULL)
		window->document->pdf_release(window->document);

	/* The sound it computes ends, telling nothing, its WebGL contexts are closed and its WebGPU ends. */
	bind_web_audio_forget(window);
	bind_webgl_forget(window);
	bind_webgpu_forget(window);

	/* The modules that compile for it are waited for no more. */
	bind_wasm_forget(window);

	/* Its locks are let go while its ports still reach, then its ends and the workers it owns are ended. */
	bind_locks_leave(window);
	bind_port_forget(window);
	bind_worker_forget(window);

	/* This context no longer delivers its own queued tasks, nor its requests' callbacks. */
	if (window->realm->managed) {
		bind_requests_cancel(window);
		bind_sockets_cancel(window);
	}
	bind_webauthn_end(window, 1);
	bind_clipboard_end(window);
	bind_timers_drop(window);
	bind_scheduler_drop(window);
	vm_jobs_retire(window->realm);
	bind_environment_disconnect(window);

	/* Succeeded: saved Window/Document/function references retain quiet state. */
	return;
}

/*
 * Ends the windows on a host's list, the host's own and every window of a
 * frame of its documents that a script may still hold, before the host's
 * memory goes while their heap stays (another page of the agent lives in
 * it).  Each is detached and left as a frame's retired window is: its saved
 * objects answer, nothing of it asks the host.
 */
void
bind_windows_retire(
	struct bind_window *own,
	struct bind_window **windows)
{
	struct bind_window *window;
	const char *user_agent;

	/* Detaches the host's own window while the host still answers (its requests, its ports end through it), and with it the windows of its frames. */
	bind_window_detach(own);

	/* Then lets go of the host, which each window's natives take as one that has nothing. */
	while (*windows != NULL) {
		window = *windows;
		window_unlist(window);
		bind_window_detach(window);

		/* The parser of a document.write, and the styles kept for its queries. */
		html_parser_destroy(window->document_parser);
		window->document_parser = NULL;
		window->document_parser_close = 0;
		bind_style_context_release(window);
		bind_style_memo_release(window);

		/* The host's calls, and what else of the embedder's the window points at. */
		user_agent = window->host.user_agent;
		memset(&window->host, 0, sizeof(window->host));
		window->host.user_agent = user_agent;
		window->remote_session = NULL;

		/* From now on its realm alone owns it. */
		window->owned = 1;
	}
}

/*
 * Tells whether an EventSource that is not closed is in the host's own window
 * or in a window of its list that is not detached.
 */
int
bind_windows_event_sources(
	const struct bind_window *own,
	const struct bind_window *windows)
{
	const struct bind_window *window;

	/* The host's own window first. */
	if (own != NULL && !own->detached && own->event_sources != 0U)
		return 1;

	/* Then the windows of its frames. */
	for (window = windows; window != NULL; window = window->list_next) {
		if (!window->detached && window->event_sources != 0U)
			return 1;
	}

	/* Succeeded: none is open. */
	return 0;
}

/* Takes a window off its host's list, when it is on one. */
static void
window_unlist(
	struct bind_window *window)
{
	/* On no list. */
	if (window->list_link == NULL)
		return;

	/* The neighbours join. */
	*window->list_link = window->list_next;
	if (window->list_next != NULL)
		window->list_next->list_link = window->list_link;
	window->list_next = NULL;
	window->list_link = NULL;
}

/*
 * Tells the window what time it is, in milliseconds since the page began
 * (the timers and the events' time stamps count from there).  The first
 * time it is told fixes performance.timeOrigin: the moment of the window's
 * time 0, so that the origin and the time read add up to Date's.  A frame
 * keeps its parent's origin, whose clock it shares.
 */
void
bind_window_set_time(
	struct bind_window *window,
	double now)
{
	struct bind_window *parent;

	/* The time only moves forward. */
	if (now > window->now)
		window->now = now;

	/* The first time told: the origin is what the system's clock read at the window's time 0. */
	if (!window->origin_fixed) {
		parent = bind_window_frame_parent(window);
		if (parent != NULL && parent->origin_fixed)
			window->time_origin = parent->time_origin;
		else
			window->time_origin = (double)(wb_os_wall_ns() / (int64_t)WINDOW_CLOCK_GRAIN_NS - (int64_t)(window->now * 10.0 + 0.5)) / 10.0;
		window->origin_fixed = 1;
	}

	/* Where the live clock counts from: the window's time as of now. */
	window->base_now = window->now;
	window->base_ns = wb_os_monotonic_ns();
}

/*
 * The time a script reads: the window's time plus the tenths of a
 * millisecond that passed since it was last given (a task that runs long still sees
 * time pass), and never less than what was last read.  The window's own time
 * stays as the task began.  Once the page's clock leaps to its timers
 * (bind_window_follow_page_clock), a read at a time already read sees
 * WINDOW_CLOCK_STEP pass instead of the monotonic clock: the same on every
 * run, whatever the machine's speed and load.
 */
double
bind_window_current_time(
	struct bind_window *window)
{
	struct bind_window *top;
	uint64_t mono;
	double now;
	double live;

	/* The time the page gave the window. */
	now = window->now;

	/* A clock that leaps to the timers moves a step at each read past the last. */
	top = window_top(window);
	if (top != NULL && top->clock_origin != 0) {
		if (window->clock_seen >= now)
			now = window->clock_seen + WINDOW_CLOCK_STEP;
		window->clock_seen = now;
		return now;
	}

	/* The time that has passed since the window was last given its time, in tenths of a millisecond. */
	if (window->base_ns != 0) {
		mono = wb_os_monotonic_ns();
		if (mono > window->base_ns) {
			live = window->base_now + (double)((mono - window->base_ns) / WINDOW_CLOCK_GRAIN_NS) / 10.0;
			if (live > now)
				now = live;
		}
	}

	/* The time only moves forward. */
	if (window->clock_seen > now)
		now = window->clock_seen;
	window->clock_seen = now;
	return now;
}

/*
 * Makes Date follow the window's time from now on: the time it reads now
 * stays what it is, and it then moves as the window's time does (also when
 * the page's clock leaps ahead to its next timer).  The scripts' reads move
 * by steps from then on (bind_window_current_time).  The frames follow their
 * top-level window's.
 */
void
bind_window_follow_page_clock(
	struct bind_window *window)
{
	double now;

	/* Already following. */
	if (window->clock_origin != 0)
		return;

	/* The origin that keeps what Date reads now: performance.timeOrigin once the window was told its time. */
	now = bind_window_current_time(window);
	if (window->origin_fixed && window->time_origin != 0)
		window->clock_origin = window->time_origin;
	else
		window->clock_origin = bind_epoch_milliseconds() - now;
}

/*
 * Brings the visibility state of the window's document up to what its page
 * and its view say (it is hidden when either says so) and, when it changed,
 * records it and fires visibilitychange at the document (bubbling, not
 * cancelable).  With leaving, the document is hidden because it is unloaded,
 * after its pagehide, so it opens no new stream (document.open, or a write
 * that would open one) while it hears that.  Its performance entry is made
 * before the event, which comes even when the entry cannot be made.  Returns
 * what firing the event returns (0 when nothing changed).
 */
static int
window_visibility_update(
	struct bind_window *window,
	int leaving)
{
	int canceled;
	int hidden;
	int status;

	/* Hidden by either reason. */
	hidden = 0;
	if (window->page_hidden || window->background)
		hidden = 1;

	/* Nothing changes: no event. */
	if (window->hidden == hidden)
		return 0;

	/* The state changes, and the document hears it. */
	window->hidden = hidden;
	(void)bind_performance_visibility(window, hidden);
	if (hidden && leaving)
		window->unload_depth++;
	status = bind_fire_event(window, &window->document->node, "visibilitychange", BIND_EVENT_BUBBLES, &canceled);
	if (hidden && leaving)
		window->unload_depth--;

	/* A document that waited hidden for its first rendering update has one now. */
	if (!hidden)
		bind_window_reveal_request(window);
	return status;
}

/* Reports the top-level window of a window's frames (the window itself when it is not a frame's), within the depth the frames go to. */
static struct bind_window *
window_top(
	struct bind_window *window)
{
	struct bind_window *top;
	struct bind_window *parent;
	unsigned depth;

	/* Up the frames' parents. */
	top = window;
	for (depth = 0; top != NULL && depth < 64U; depth++) {
		parent = bind_window_frame_parent(top);
		if (parent == NULL)
			break;
		top = parent;
	}
	return top;
}

/* Reads Date's time for a window's realm: its top-level window's origin plus its time once it follows the page's clock, else the system's clock. */
static double
window_date_clock(
	struct vm_realm *realm)
{
	struct bind_window *window;
	struct bind_window *top;

	/* The top-level window keeps whether the page's clock is followed. */
	window = bind_window_of(realm);
	top = window_top(window);

	/* Not following: the system's clock. */
	if (window == NULL || top == NULL || top->clock_origin == 0)
		return bind_epoch_milliseconds();

	/* Following: the origin plus the time the window's script sees. */
	return top->clock_origin + bind_window_current_time(window);
}

/*
 * Records that the window's load event has finished dispatching: a
 * navigation from then on adds an entry to the history instead of
 * replacing the current one.
 */
void
bind_window_set_load_ended(
	struct bind_window *window)
{
	int first;

	/* The flag only goes one way. */
	first = !window->load_ended;
	window->load_ended = 1;

	/* A refresh read before this starts its time now (one that cannot be queued for lack of memory does not run). */
	if (first && window->refresh_queued)
		(void)bind_refresh_loaded(window);
}

/*
 * Stops the loading of the window's document (window.stop): aborts its
 * parser, if one is active, makes the document complete without the
 * events that follow a parse, and stops the loading of its document's
 * child frames.  Returns the readiness event's status.
 */
int
bind_window_stop_loading(
	struct bind_window *window)
{
	int status;

	/* Stops this window and its nested frames from depth 0. */
	status = window_stop_loading(window, 0U);
	if (status != 0)
		return status;

	/* Succeeded: loading stopped for the window and its child frames. */
	return 0;
}

/* Stops loading of one window and recursively stops its live child frames. */
static int
window_stop_loading(
	struct bind_window *window,
	unsigned depth)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *element;
	struct bind_window *child;
	struct bind_window **children;
	struct vm_cell **roots;
	size_t count;
	size_t index;
	size_t rooted;
	int active;
	int aborted;
	int host_aborted;
	int dropped;
	int status;

	/* A detached window, or one past the frame nesting limit, has nothing to stop. */
	if (window->detached || depth > 64U)
		return 0;

	/* Aborts an active parser owned by the window before consulting the host. */
	aborted = 0;
	if (!window->parser_aborted && window->document_parser != NULL) {
		active = html_parser_active(window->document_parser);
		if (active) {
			html_parser_abort(window->document_parser);
			aborted = 1;
			window->parser_aborted = 1;
		}
	}

	/*
	 * Tells the host to abort a host-owned parse or frame wait, drop queued
	 * scripts if aborted, and cancel pending fetches of child frames even
	 * when this window itself is already complete.
	 */
	host_aborted = 0;
	if (window->host.stop_parser != NULL)
		host_aborted = window->host.stop_parser(window->host.context, window);
	if (!window->parser_aborted && !aborted && host_aborted) {
		aborted = 1;
		window->parser_aborted = 1;
	}

	/* The scripts of the document still on their way are given up, and a parsed document loses a load that has not come. */
	dropped = 0;
	if (window->host.stop_loads != NULL) {
		status = window->host.stop_loads(window->host.context, window, &dropped);
		if (status != 0)
			return status;
	}

	/* Updates readiness before descending so listeners see this document complete first. */
	status = 0;
	if (aborted || dropped) {
		bind_window_set_load_ended(window);
		status = bind_window_update_ready_state(window, "complete");
		if (status != 0 || window->detached)
			return status;
	}

	/* Counts live child windows in tree order so their realms can be rooted across callbacks. */
	if (window->document == NULL || depth >= 64U)
		return 0;
	count = 0;
	for (element = dom_embedder_first(&cursor, window->document); element != NULL; element = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&element->node);
		if (child != NULL && !child->detached)
			count++;
	}
	if (count == 0)
		return 0;

	/* Allocates the snapshot of child windows and their realm roots. */
	children = calloc(count, sizeof(*children));
	if (children == NULL)
		return ENOMEM;
	roots = calloc(count, sizeof(*roots));
	if (roots == NULL) {
		free(children);
		return ENOMEM;
	}

	/* Snapshots live child windows and pins each child realm before any nested event runs. */
	index = 0;
	for (element = dom_embedder_first(&cursor, window->document); element != NULL && index < count; element = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&element->node);
		if (child != NULL && !child->detached) {
			children[index] = child;
			roots[index] = &child->realm->cell;
			index++;
		}
	}
	count = index;
	for (rooted = 0; rooted < count; rooted++) {
		status = vm_heap_add_root(window->realm->heap, &roots[rooted]);
		if (status != 0)
			break;
	}

	/* Recursively stops each still-live child frame in tree order. */
	for (index = 0; status == 0 && index < count; index++) {
		if (!children[index]->detached)
			status = window_stop_loading(children[index], depth + 1U);
	}

	/* Releases every registered root in reverse order before freeing the snapshot arrays. */
	while (rooted != 0) {
		rooted--;
		vm_heap_remove_root(window->realm->heap, &roots[rooted]);
	}
	free(roots);
	free(children);

	/* Propagates any readiness or allocation error from a child frame. */
	if (status != 0)
		return status;

	/* Succeeded: this window and its child frames have stopped loading. */
	return 0;
}

/*
 * Records that the window's document is being left for another one in its
 * frame, whose pagehide event is to be fired.
 */
void
bind_window_set_unloading(
	struct bind_window *window)
{
	/* The flag only goes one way. */
	window->unloading = 1;
}

/*
 * Records that the window's page is left (hidden nonzero) or shown again,
 * and fires visibilitychange at its document when its visibility state
 * changes.  Returns what firing the event returns (0 when nothing changed).
 */
int
bind_window_set_hidden(
	struct bind_window *window,
	int hidden)
{
	int status;

	/* The flag is 0 or 1. */
	window->page_hidden = hidden != 0;

	/* A page that is left opens no new stream while its document hears of it. */
	status = window_visibility_update(window, window->page_hidden);
	return status;
}

/*
 * Records that the view showing the window's page is not seen (background
 * nonzero) or is seen again, and fires visibilitychange at its document when
 * its visibility state changes.  Returns what firing the event returns (0
 * when nothing changed).
 */
int
bind_window_set_background(
	struct bind_window *window,
	int background)
{
	int status;

	/* The flag is 0 or 1. */
	window->background = background != 0;

	/* The page is not left: its document may open a new stream while it hears of it. */
	status = window_visibility_update(window, 0);
	return status;
}

/*
 * Records that a window just made shows a page that is not seen: its
 * document is born hidden.  No event fires, as nothing has heard of the
 * other state.
 */
void
bind_window_start_background(
	struct bind_window *window)
{
	/* Both flags from the start. */
	window->background = 1;
	window->hidden = 1;
}

/*
 * Tells the window the size of the viewport, in CSS pixels: the whole
 * numbers innerWidth and innerHeight report, and the real sizes
 * visualViewport and the media queries see.
 */
void
bind_window_set_viewport_exact(
	struct bind_window *window,
	int width,
	int height,
	double exact_width,
	double exact_height)
{
	/* The sizes before the document has loaded are the one the page starts with, which no resize event reports. */
	if (!window->viewport_reported || !window->load_ended) {
		window->viewport_reported = 1;
		window->reported_width = width;
		window->reported_height = height;
		window->reported_exact_width = exact_width;
		window->reported_exact_height = exact_height;
	}

	/* The media query lists are asked again when a size changes. */
	if (width != window->viewport_width || height != window->viewport_height ||
	    exact_width != window->viewport_exact_width || exact_height != window->viewport_exact_height)
		window->media_changed = 1;

	/* The sizes. */
	window->viewport_width = width;
	window->viewport_height = height;
	window->viewport_exact_width = exact_width;
	window->viewport_exact_height = exact_height;
}

/* Gives the real sizes of the window's viewport, in CSS pixels (visualViewport's and the media queries'). */
void
bind_window_viewport_exact(
	const struct bind_window *window,
	double *width,
	double *height)
{
	*width = window->viewport_exact_width;
	*height = window->viewport_exact_height;
}

/*
 * Tells the window the size of the viewport, in CSS pixels
 * (innerWidth and innerHeight), a whole number of them.
 */
void
bind_window_set_viewport(
	struct bind_window *window,
	int width,
	int height)
{
	bind_window_set_viewport_exact(window, width, height, (double)width, (double)height);
}

/*
 * Tells the window how many device pixels one CSS pixel is
 * (devicePixelRatio, and the resolution media queries); a value that is
 * not a positive number is 1.
 */
void
bind_window_set_device_scale(
	struct bind_window *window,
	double scale)
{
	/* Not a positive number (a NaN fails the test too). */
	if (!(scale > 0.0))
		scale = 1.0;

	/* The media query lists are asked again when the ratio changes. */
	if (scale != window->device_scale)
		window->media_changed = 1;
	window->device_scale = scale;
}

/*
 * Tells the window how many images with loading=lazy wait to come near the viewport; a rendering update is asked for
 * when the first of them starts to wait (the page looks at them in it), and scrolls and layouts ask for more after it.
 */
void
bind_window_set_lazy_pending(
	struct bind_window *window,
	size_t count)
{
	size_t before;

	before = window->lazy_pending;
	window->lazy_pending = count;
	if (before == 0 && count != 0 && !window->rendering_active)
		(void)bind_rendering_request(window);
}

/*
 * Tells the window the size of the screen in CSS pixels (0 and 0 when it
 * is not known), which screen and device-width see.
 */
void
bind_window_set_screen(
	struct bind_window *window,
	int width,
	int height)
{
	/* Not known: the viewport stands for it. */
	if (width <= 0 || height <= 0) {
		width = 0;
		height = 0;
	}

	/* The media query lists are asked again when the size changes. */
	if (width != window->screen_width || height != window->screen_height)
		window->media_changed = 1;
	window->screen_width = width;
	window->screen_height = height;
}

/*
 * Gives a frame's window the screen its parent has, in the frame's own CSS
 * pixels: the same screen, which is as many of the frame's CSS pixels as the
 * parent's pixels over the frame's (the device pixels in a CSS pixel of each
 * give the proportion; a frame laid out at a zoom has larger CSS pixels, so
 * it sees a smaller screen).  A screen the parent does not know is not
 * known to the frame either.  Tell the frame's device scale first.
 */
void
bind_window_inherit_screen(
	struct bind_window *window,
	const struct bind_window *parent)
{
	double ratio;
	double width;
	double height;

	/* Not known: the frame's viewport stands for it as for the parent's. */
	if (parent->screen_width <= 0 || parent->screen_height <= 0) {
		bind_window_set_screen(window, 0, 0);
		return;
	}

	/* The parent's CSS pixel in the frame's. */
	ratio = 1.0;
	if (parent->device_scale > 0.0 && window->device_scale > 0.0)
		ratio = parent->device_scale / window->device_scale;
	width = (double)parent->screen_width * ratio + 0.5;
	height = (double)parent->screen_height * ratio + 0.5;
	if (width < 1.0)
		width = 1.0;
	if (height < 1.0)
		height = 1.0;
	if (width > (double)INT_MAX || height > (double)INT_MAX) {
		bind_window_set_screen(window, parent->screen_width, parent->screen_height);
		return;
	}
	bind_window_set_screen(window, (int)width, (int)height);
}

/*
 * Tells the window, and the frames nested in its document, the view's color
 * scheme (dark nonzero for the dark one), which their media queries and
 * matchMedia see.
 */
void
bind_window_set_color_scheme(
	struct bind_window *window,
	int dark)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;

	/* The media query lists are asked again when the scheme changes. */
	if ((dark != 0) != (window->dark != 0))
		window->media_changed = 1;

	/* The scheme as 0 or 1. */
	window->dark = 0;
	if (dark)
		window->dark = 1;

	/* The frames' documents, to the depth the timers go to. */
	if (window->document == NULL || window->context_depth >= 64U)
		return;
	for (walk = dom_embedder_first(&cursor, window->document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child != NULL && !child->detached)
			bind_window_set_color_scheme(child, dark);
	}
}

/*
 * Tells the window whether the program's window is fullscreen (fullscreen
 * nonzero), which its display-mode media queries and matchMedia see.
 */
void
bind_window_set_window_fullscreen(
	struct bind_window *window,
	int fullscreen)
{
	/* The media query lists are asked again when it changes. */
	if ((fullscreen != 0) != (window->window_fullscreen != 0))
		window->media_changed = 1;

	/* As 0 or 1. */
	window->window_fullscreen = 0;
	if (fullscreen)
		window->window_fullscreen = 1;
}

/*
 * Sets the document's readiness (document.readyState): "loading",
 * "interactive" or "complete", a static string.
 */
void
bind_window_set_ready_state(
	struct bind_window *window,
	const char *state)
{
	/* The string itself is kept. */
	window->ready_state = state;
}

/*
 * Moves the document's readiness to "interactive" or "complete" and tells
 * the scripts: readystatechange fires at the document (it does not
 * bubble) when the state changes.
 */
int
bind_window_update_ready_state(
	struct bind_window *window,
	const char *state)
{
	return bind_window_update_ready_state_covered(VM_COVER_NONE, window, state);
}

int
bind_window_update_ready_state_covered(
	struct vm_cover cover,
	struct bind_window *window,
	const char *state)
{
	int canceled;
	int status;

	/* A state that is already current is no change. */
	if (window->ready_state == state || strcmp(window->ready_state, state) == 0)
		return 0;
	window->ready_state = state;

	/* The navigation entry keeps when the document became interactive and complete. */
	if (strcmp(state, "interactive") == 0)
		bind_performance_moment(window, BIND_MOMENT_DOM_INTERACTIVE);
	else if (strcmp(state, "complete") == 0)
		bind_performance_moment(window, BIND_MOMENT_DOM_COMPLETE);

	/* The change is heard at the document. */
	status = bind_fire_event_covered(cover, window, &window->document->node, "readystatechange", 0, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: the state is set and announced. */
	return 0;
}

/*
 * Fires DOMContentLoaded at the window's document, bubbling to the window,
 * and keeps when its dispatch began and ended for the navigation entry.
 */
int
bind_fire_dom_content_loaded(
	struct bind_window *window)
{
	return bind_fire_dom_content_loaded_covered(VM_COVER_NONE, window);
}

int
bind_fire_dom_content_loaded_covered(
	struct vm_cover cover,
	struct bind_window *window)
{
	int canceled;
	int status;

	/* The dispatch between its two moments; the second is kept even when a listener fails. */
	bind_performance_moment(window, BIND_MOMENT_CONTENT_LOADED_START);
	status = bind_fire_event_covered(cover, window, &window->document->node, "DOMContentLoaded", BIND_EVENT_BUBBLES, &canceled);
	bind_performance_moment(window, BIND_MOMENT_CONTENT_LOADED_END);

	/* Succeeded when the dispatch did. */
	return status;
}

/*
 * Fires the window's load event, keeps when its dispatch began and ended
 * for the navigation entry, and tells that entry's observers.
 */
int
bind_fire_window_load(
	struct bind_window *window)
{
	return bind_fire_window_load_covered(VM_COVER_NONE, window);
}

int
bind_fire_window_load_covered(
	struct vm_cover cover,
	struct bind_window *window)
{
	int canceled;
	int status;
	int loaded;

	/* The document's svg elements hear theirs first; a window their listeners closed has none to hear. */
	status = window_fire_svg_loads(window);
	if (status != 0 || window->detached)
		return status;

	/* The dispatch between its two moments. */
	bind_performance_moment(window, BIND_MOMENT_LOAD_START);
	status = bind_fire_event_covered(cover, window, NULL, "load", BIND_EVENT_DOCUMENT, &canceled);
	loaded = bind_performance_loaded(window);

	/* The dispatch's failure comes first. */
	if (status != 0)
		return status;

	/* Succeeded when the entry could be told too. */
	return loaded;
}

/* Fires load, which does not bubble, at each outermost svg element of the window's document (one in no SVG content but a foreignObject's), in tree order. */
static int
window_fire_svg_loads(
	struct bind_window *window)
{
	const struct bind_listeners *listeners;
	struct dom_document *document;
	struct dom_node *node;
	struct dom_node *above;
	struct vm_object *made;
	vm_value found;
	size_t index;
	size_t mark;
	int canceled;
	int heard;
	int status;

	/* The elements are gathered before any listener changes the tree; the array keeps them. */
	document = window->document;
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &found);
	status = 0;
	for (node = document->node.first_child; status == 0 && node != NULL; node = dom_shadow_following(node, &document->node)) {
		above = node->parent;
		if (!dom_element_is(node, DOM_NS_SVG, DOM_TAG_SVG) || (above->type == DOM_ELEMENT &&
		    ((struct dom_element *)above)->ns == DOM_NS_SVG && ((struct dom_element *)above)->tag != DOM_TAG_FOREIGNOBJECT))
			continue;

		/* Only one that something hears: a handler still in its attribute, a listener of its own, or a capturing one above. */
		heard = dom_attribute_ascii((struct dom_element *)node, "onload") != NULL;
		for (above = node; !heard && above != NULL; above = above->parent) {
			listeners = (const struct bind_listeners *)above->listeners;
			for (index = 0; !heard && listeners != NULL && index < listeners->count; index++)
				heard = (above == node || listeners->items[index].capture) && vm_string_equal_ascii(listeners->items[index].type, "load");
		}
		if (heard && found == VM_VALUE_UNDEFINED) {
			made = vm_array_create(window->realm->heap, window->realm->array_prototype);
			if (made == NULL)
				status = ENOMEM;
			else
				found = vm_value_cell(made);
		}
		if (heard && status == 0)
			status = bind_array_push_node(window, vm_object_of(found), node);
	}

	/* Each hears it, unless a listener before took it or the document away. */
	for (index = 0; status == 0 && found != VM_VALUE_UNDEFINED && index < vm_object_of(found)->length && !window->detached && window->document == document; index++) {
		node = bind_node_of(vm_object_elements(vm_object_of(found))[index]);
		if (dom_is_connected(node) && node->document == document)
			status = bind_fire_event(window, node, "load", 0, &canceled);
	}

	/* Reports any collection or dispatch failure after releasing the array pin. */
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: every matching SVG element heard its load event. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Makes a classic script element the running one (document.currentScript)
 * until bind_window_leave_script, keeping the one it replaces. A module
 * (script NULL), and a script whose root is a shadow root or the contents of
 * a template the parser is making a declarative shadow root, leave it null.
 * Fails only when memory runs out.
 */
int
bind_window_enter_script(
	struct bind_window *window,
	struct dom_element *script,
	struct bind_script_scope *scope)
{
	struct dom_node *root;
	int error;

	/* The replaced one comes back afterwards, and the running one is kept alive while it runs. */
	scope->saved = window->current_script != NULL ? &window->current_script->cell : NULL;
	scope->running = script != NULL ? &script->node.cell : NULL;
	error = vm_heap_add_root(window->realm->heap, &scope->saved);
	if (error != 0)
		return error;
	error = vm_heap_add_root(window->realm->heap, &scope->running);
	if (error != 0) {
		vm_heap_remove_root(window->realm->heap, &scope->saved);
		return error;
	}

	/* A script in a shadow tree is not named. */
	window->current_script = NULL;
	if (script != NULL) {
		root = dom_tree_root(&script->node);
		if (dom_fragment_host(root) == NULL)
			window->current_script = &script->node;
	}

	/* Succeeded: the script is the running one. */
	return 0;
}

/* Puts back the running script that bind_window_enter_script replaced. */
void
bind_window_leave_script(
	struct bind_window *window,
	struct bind_script_scope *scope)
{
	window->current_script = (struct dom_node *)scope->saved;
	vm_heap_remove_root(window->realm->heap, &scope->running);
	vm_heap_remove_root(window->realm->heap, &scope->saved);
}

/*
 * Runs a classic script's source text in the window, then a microtask
 * checkpoint.
 *
 * A syntax error or an exception is reported as an uncaught exception (an
 * error event at the window, then the console unless it is canceled), and
 * is not a failure; name says where the
 * script came from.  Returns 0, or ENOMEM.
 */
int
bind_run_script(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name)
{
	return bind_run_script_covered(VM_COVER_NONE, window, source, length, name);
}

int
bind_run_script_covered(
	struct vm_cover cover,
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name)
{
	int status;

	/* A timer's string is a classic script of the document: its URL names it and its errors are not muted. */
	status = bind_run_script_source_covered(cover, window, source, length, name, 1, 0);
	if (status != 0)
		return status;

	/* Succeeded: the script ran or its normal failure was reported. */
	return 0;
}

/*
 * Runs a classic script with explicit native knowledge that its source is inline.
 *
 * Only actual inline loader paths set known_inline; diagnostic names never establish origin.
 * trusted says a policy's nonce or 'strict-dynamic' let the script in: what it imports is let in too.
 *
 * The name must stay valid for the whole call, even when the script changes the document's URL;
 * a caller that takes it from mutable page state passes its own copy.
 */
int
bind_run_script_source(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name,
	int known_inline,
	int trusted)
{
	return bind_run_script_source_covered(VM_COVER_NONE, window, source, length, name, known_inline, trusted);
}

int
bind_run_script_source_covered(
	struct vm_cover cover,
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name,
	int known_inline,
	int trusted)
{
	int status;

	/* A source of its own: its places count from its first character. */
	status = bind_run_script_at_covered(cover, window, source, length, name, known_inline, trusted, 1U, 1U);
	return status;
}

/*
 * Runs a classic script as bind_run_script_source does, whose text starts
 * on line and in column (1-based) of its document, as a parser-inserted
 * inline script's does: its errors and stacks give the document's places.
 */
int
bind_run_script_at(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name,
	int known_inline,
	int trusted,
	uint32_t line,
	uint32_t column)
{
	return bind_run_script_at_covered(VM_COVER_NONE, window, source, length, name, known_inline, trusted, line, column);
}

int
bind_run_script_at_covered(
	struct vm_cover cover,
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name,
	int known_inline,
	int trusted,
	uint32_t line,
	uint32_t column)
{
	int status;

	/* Its completion value is not wanted. */
	status = window_script_classic(cover, window, source, length, name, known_inline, trusted, line, column, NULL, NULL);
	return status;
}

/*
 * Runs an inline script of the document that also gives the string it ended
 * with (a javascript: URL's), appended to made with *string set.
 */
int
bind_run_script_made(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name,
	struct wb_units *made,
	int *string)
{
	int status;

	status = window_script_classic(VM_COVER_NONE, window, source, length, name, 1, 0, 1U, 1U, made, string);
	return status;
}

/* Carries out bind_run_script_at and bind_run_script_made: the sandbox's check, then the script and its checkpoint in a unit. */
static int
window_script_classic(
	struct vm_cover cover,
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *name,
	int known_inline,
	int trusted,
	uint32_t line,
	uint32_t column,
	struct wb_units *made,
	int *string)
{
	void *unit;
	int kind;
	int status;

	/* A document whose sandbox (its own or inherited) lacks allow-scripts runs no script, whatever asked for it. */
	if ((window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* An inline script is the document's own; any other name tells nothing of where the script came from. */
	kind = WINDOW_SCRIPT_UNKNOWN;
	if (known_inline)
		kind = WINDOW_SCRIPT_INLINE;

	/* The script is a unit of work of its own, unless it runs inside one. */
	unit = bind_unit_begin(window, 0);
	status = window_script_run(cover, window, source, length, NULL, name, kind, trusted, BIND_SCRIPT_BY_URL, line, column, made, string);
	bind_unit_end(unit);

	/* Reports how the script ended. */
	if (status != 0)
		return status;

	/* Succeeded: the script ran, or its error was reported. */
	return 0;
}

/*
 * Makes the source metadata of the document's own script (the Document's URL,
 * errors not muted) for code the window compiles itself, such as an event
 * handler attribute's function.  The caller keeps *source alive while it
 * attaches it.  Returns 0 or ENOMEM.
 */
int
bind_inline_source(
	struct bind_window *window,
	vm_value *source)
{
	int status;

	/* No flags: an ordinary script of the document. */
	status = bind_inline_source_flagged(window, 0U, NULL, source);
	return status;
}

/*
 * Makes the metadata bind_inline_source does, with the given VM_SOURCE_* flags (a module the policies let in, for one) and the
 * base URL its import() calls resolve against (NULL: the document's base at the time of the call).
 */
int
bind_inline_source_flagged(
	struct bind_window *window,
	uint32_t flags,
	const char *base_text,
	vm_value *source)
{
	struct vm_script_source *made;
	struct vm_string *url;
	struct vm_string *base;
	struct vm_cell *root;
	struct wb_buffer text;
	int status;

	/* The Document's URL, as a string. */
	*source = VM_VALUE_UNDEFINED;
	wb_buffer_init(&text);
	status = bind_document_url(window->document, 0, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	url = vm_string_fixed_utf8(window->realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (url == NULL)
		return ENOMEM;

	/* The base URL, when one is given (the URL is kept alive meanwhile). */
	base = NULL;
	if (base_text != NULL) {
		root = &url->cell;
		status = vm_heap_add_root(window->realm->heap, &root);
		if (status != 0)
			return status;
		base = vm_string_fixed_utf8(window->realm->heap, base_text, strlen(base_text));
		vm_heap_remove_root(window->realm->heap, &root);
		if (base == NULL)
			return ENOMEM;
	}

	/* The metadata. */
	made = vm_script_source_create(window->realm->heap, url, base, flags);
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: the metadata. */
	*source = vm_value_cell(made);
	return 0;
}

/*
 * Runs a classic script that was fetched from a URL (an absolute one; a file
 * of the local file system is a file: URL), as bind_run_script_source does.
 *
 * The URL says where the script's errors are from.  It must stay valid for
 * the whole call.  Whether the errors are muted for the page is disclosure
 * (a BIND_SCRIPT_*; by the URL, those of a script of another origin are).
 * trusted is as for bind_run_script_source.
 */
int
bind_run_script_external(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *url,
	int trusted,
	int disclosure)
{
	return bind_run_script_external_covered(VM_COVER_NONE, window, source, length, url, trusted, disclosure);
}

int
bind_run_script_external_covered(
	struct vm_cover cover,
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *url,
	int trusted,
	int disclosure)
{
	void *unit;
	int status;

	/* A document whose sandbox (its own or inherited) lacks allow-scripts runs no script, whatever asked for it. */
	if ((window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* The script is a unit of work of its own, unless it runs inside one. */
	unit = bind_unit_begin(window, 0);
	status = window_script_run(cover, window, source, length, NULL, url, WINDOW_SCRIPT_EXTERNAL, trusted, disclosure, 1U, 1U, NULL, NULL);
	bind_unit_end(unit);

	/* Reports how the script ended. */
	if (status != 0)
		return status;

	/* Succeeded: the script ran, or its error was reported. */
	return 0;
}

/*
 * Runs a classic script fetched from a URL whose text was prepared ahead
 * (js/prepare.h), as bind_run_script_external runs it from its text.
 *
 * The script prepared is only borrowed: the caller lets it go, whether it
 * ran or not.
 */
int
bind_run_script_prepared(
	struct bind_window *window,
	struct js_prepared *prepared,
	const char *url,
	int trusted,
	int disclosure)
{
	return bind_run_script_prepared_covered(VM_COVER_NONE, window, prepared, url, trusted, disclosure);
}

int
bind_run_script_prepared_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct js_prepared *prepared,
	const char *url,
	int trusted,
	int disclosure)
{
	void *unit;
	int status;

	/* A document whose sandbox (its own or inherited) lacks allow-scripts runs no script, whatever asked for it. */
	if ((window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* The script is a unit of work of its own, unless it runs inside one. */
	unit = bind_unit_begin(window, 0);
	status = window_script_run(cover, window, NULL, 0, prepared, url, WINDOW_SCRIPT_EXTERNAL, trusted, disclosure, 1U, 1U, NULL, NULL);
	bind_unit_end(unit);

	/* Reports how the script ended. */
	if (status != 0)
		return status;

	/* Succeeded: the script ran, or its error was reported. */
	return 0;
}

/* Runs a classic script a worker imports (bind.h): no unit of its own and no report, the error being the caller's. */
int
bind_run_script_import(
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	const char *url,
	int disclosure,
	int *muted)
{
	vm_value completion;
	size_t mark;
	int status;

	/* Told before the script runs, which may change what the window owns. */
	*muted = window_script_muted(window, url, disclosure);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &completion);
	status = window_run_source(VM_COVER_NONE, window, source, length, NULL, WINDOW_SCRIPT_EXTERNAL, url, 0, disclosure, 1U, 1U, &completion);
	vm_pin_leave(window->realm->heap, mark);

	/* Reports how the script ended. */
	return status;
}

/* Runs a classic script's source text, or the script prepared ahead from it (NULL for none), and its checkpoint (bind_run_script_source), inside its unit. */
static int
window_script_run(
	struct vm_cover cover,
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	struct js_prepared *prepared,
	const char *name,
	int kind,
	int trusted,
	int disclosure,
	uint32_t line,
	uint32_t column,
	struct wb_units *made,
	int *string)
{
	vm_value completion;
	int64_t started;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &completion);

	/* Runs the script, and tells the host how long that took. */
	started = wb_stats_now_us();
	status = window_run_source(cover, window, source, length, prepared, kind, name, trusted, disclosure, line, column, &completion);

	/* A string the script ended with is copied at once, before anything can collect it. */
	if (status == 0 && made != NULL && vm_value_is_string(completion)) {
		*string = 1;
		status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(completion), made);
	}
	if (!window->detached && window->host.script_time != NULL)
		window->host.script_time(window->host.context, name, kind == WINDOW_SCRIPT_INLINE, wb_stats_now_us() - started);

	/* An exception, a script's syntax error among them, is reported and cleared. */
	if (status == VM_THROWN) {
		/* An exception is reported and cleared. */
		window_report_exception(window, window->realm->exception);
		window->realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}

	/* A task asked to end leaves without its microtasks, up to whoever began it. */
	if (status == VM_TERMINATED) {
		bind_window_terminated(window);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Any other failure (memory ran out, or the engine reached a limit it cannot report as an exception) ends the script; say so. */
	if (status != 0)
		window_report_internal(window, status, name);

	/* A worker out of memory ends, and its owner hears of it; a page goes on without the script. */
	if (status == ENOMEM && window->worker)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The microtasks the script queued. */
	status = bind_checkpoint_covered(cover, window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the script ran, or its error was reported. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Says that a script or callback stopped by an error that is not an exception, and which one. */
static void
window_report_internal(
	struct bind_window *window,
	int status,
	const char *name)
{
	struct wb_buffer line;

	/* The error's line. */
	wb_buffer_init(&line);
	if (wb_buffer_printf(&line, "Uncaught InternalError: the script stopped (%s) (%s)", wb_os_error_text(status), name) == 0)
		bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&line);
}

/* Says that the microtask queue stopped by an error that is not an exception. */
static void
window_report_stop(
	struct bind_window *window,
	int status)
{
	struct wb_buffer line;

	/* A task asked to end is no fault of the microtasks: it is told once for the task. */
	if (status == VM_TERMINATED) {
		bind_window_terminated(window);
		return;
	}

	/* The error's line. */
	wb_buffer_init(&line);
	if (wb_buffer_printf(&line, "Uncaught InternalError: a microtask stopped (%s)", wb_os_error_text(status)) == 0)
		bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&line);
}

/*
 * Runs a microtask checkpoint: every queued microtask of the agent (the
 * frames of a page share one queue), each exception reported through the
 * Window of the realm it was thrown in and its console default.
 */
int
bind_checkpoint(
	struct bind_window *window)
{
	return bind_checkpoint_covered(VM_COVER_NONE, window);
}

int
bind_checkpoint_covered(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct bind_window *walk;
	void *unit;
	int depth;
	int status;

	/* The checkpoint is a unit of work of its own, unless it runs inside one. */
	unit = bind_unit_begin(window, 0);
	status = window_checkpoint_run(cover, window);
	bind_unit_end(unit);

	/* A script that changed the document moves what an observer watches: its own, and the ones of the frames above it (their roots or targets may be in it). */
	for (walk = window, depth = 0; status == 0 && walk != NULL && depth < 64; walk = bind_window_frame_parent(walk), depth++) {
		if ((walk->intersection_count != 0 || walk->resize_count != 0 || walk->lazy_pending != 0) && walk->document != NULL &&
		    bind_observer_generation(walk) != walk->observer_generation)
			status = bind_layout_observer_note(walk);
	}
	if (status == 0 && !window->detached && window->document != NULL && window->document->generation != window->frames_generation &&
	    window->host.frames_note != NULL) {
		window->frames_generation = window->document->generation;
		window->host.frames_note(window->host.context, window, BIND_FRAMES_CHANGED);
	}

#if VM_HEAP_NEW
	/* The heap hears of the end of every callback. */
	window_callback_end(cover, window);
#endif

	/* Reports how the checkpoint ended. */
	if (status != 0)
		return status;

	/* Succeeded: the microtasks ran. */
	return 0;
}

/*
 * Runs the microtask checkpoint that comes before a script the parser reached: the observers hear of what the parser
 * put in, and their callbacks may take the script out.  *present is 0 when the script is no longer in the window's
 * document; it is then one a later insertion may run.
 */
int
bind_script_checkpoint(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_element *script,
	int *present)
{
	struct vm_heap *heap;
	struct vm_cell *script_root;
	struct vm_cover task;
	vm_value kept_realm;
	size_t mark;
	int connected;
	int status;

	/* The script is held while the callbacks run, which may take it out of the tree. */
	*present = 0;
	heap = window->realm->heap;
	script_root = &script->node.cell;
	status = vm_heap_add_root(heap, &script_root);
	if (status != 0)
		return status;

	/* So is the window, which they may detach; the callbacks are a piece of work of their own unless they run inside one. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);
	task = vm_cover_task_begin(heap);
	if (task.segment != 0U)
		cover = task;
	status = bind_checkpoint_covered(cover, window);
	vm_cover_task_end(heap, task);
	vm_pin_leave(heap, mark);
	vm_heap_remove_root(heap, &script_root);
	if (status != 0)
		return status;

	/* One taken out is given up as the parser gives up a script, so that putting it back can run it. */
	connected = script->node.document == window->document && dom_is_connected(&script->node);
	if (!connected) {
		script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
		return 0;
	}

	/* Succeeded: the script is still where the parser put it. */
	*present = 1;
	return 0;
}

/*
 * Runs a microtask checkpoint as bind_checkpoint_covered does, without the
 * host's frame work: for a checkpoint in the middle of the parser's token,
 * where no other script or parse may begin.
 */
int
bind_microtasks_covered(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct vm_cell *realm_root;
	void *unit;
	unsigned depth;
	int registered;
	int running;
	int status;

	/* A detached window delivers nothing, and only the outermost script of the agent ends in a checkpoint. */
	if (window->detached)
		return 0;
	running = vm_jobs_running(window->realm->heap);
	depth = vm_script_depth(window->realm->heap);
	if (running || depth != 0U)
		return 0;

	/* A job can retire this child while its checkpoint still owns the Window record. */
	unit = bind_unit_begin(window, 0);
	realm_root = NULL;
	registered = 0;
	status = 0;
	if (window->realm->managed) {
		realm_root = &window->realm->cell;
		status = vm_heap_add_root(window->realm->heap, &realm_root);
		registered = status == 0;
	}
	if (status == 0)
		status = window_jobs_run(cover, window);
	if (registered)
		vm_heap_remove_root(window->realm->heap, &realm_root);
	bind_unit_end(unit);
	if (status != 0)
		return status;

	/* Succeeded: the microtasks ran. */
	return 0;
}

/*
 * Begins a unit of the window's thread's work (vm_agent_unit_begin; weak
 * for a phase of the round) in the agent of the window's heap.  Returns
 * what bind_unit_end takes (NULL when no unit began).
 */
void *
bind_unit_begin(
	struct bind_window *window,
	int weak)
{
	struct vm_agent *agent;
	struct vm_agent *began;

	/* The agent the window's scripts run in. */
	agent = vm_heap_agent(window->realm->heap);
	began = vm_agent_unit_begin(agent, weak);

	/* Succeeded: the unit, or none. */
	return began;
}

/* Ends a unit bind_unit_begin began (NULL: none began). */
void
bind_unit_end(
	void *unit)
{
	/* The agent's unit. */
	vm_agent_unit_end(unit);
}

#if VM_HEAP_NEW
/*
 * Tells the heap that a callback and its microtasks have ended, when it was
 * the outermost one.  The heap alone decides what there is to collect.
 */
static void
window_callback_end(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct vm_heap *heap;
	vm_value kept_realm;
	unsigned depth;
	size_t mark;
	int running;

	/* A script around the callback goes on, or the microtasks do. */
	heap = window->realm->heap;
	depth = vm_script_depth(heap);
	running = vm_jobs_running(heap);
	if (depth != 0U || running)
		return;

	/* The caller goes on with the window, which a script may have detached. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);
	vm_heap_callback_end(heap, cover);
	vm_pin_leave(heap, mark);
}
#endif

/* Runs a microtask checkpoint (bind_checkpoint), inside its unit. */
static int
window_checkpoint_run(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct vm_agent *agent;
	struct vm_segment_call call;
	struct vm_cell *realm_root;
	const void *began_on;
	int covered;
	int registered;
	int status;

	/* A detached context never delivers work queued by later saved functions. */
	if (window->detached) {
		vm_jobs_retire(window->realm);
		bind_mutation_dropped(window, 0);
		return 0;
	}

	/* HTML's checkpoint flag (the agent's) prevents an error listener from running the same active microtask again. */
	if (vm_jobs_running(window->realm->heap))
		return 0;

	/* Only the outermost script of the agent, in any frame, ends in a checkpoint. */
	if (vm_script_depth(window->realm->heap) != 0)
		return 0;

	/* Foreign callbacks can retire this child while its native checkpoint still owns the Window record. */
	realm_root = NULL;
	registered = 0;
	if (window->realm->managed) {
		realm_root = &window->realm->cell;
		status = vm_heap_add_root(window->realm->heap, &realm_root);
		if (status != 0)
			return status;
		registered = 1;
	}

	/* The queued microtasks. */
	status = window_jobs_run(cover, window);
	if (status != 0)
		goto cleanup;

	/* Host frame processing follows the completed checkpoint and may legitimately request another one. */
	if (status == 0 &&
	    !window->detached &&
	    vm_script_depth(window->realm->heap) == 0 &&
	    window->host.checkpoint != NULL) {
		/* An uncovered checkpoint must keep host work from beginning a fresh covered task beneath unrooted callers. */
		agent = vm_heap_agent(window->realm->heap);
		covered = vm_cover_holds(agent, cover);
		if (!covered)
			vm_segment_enter(agent, VM_COVER_NONE, __func__, &call);

		/* A covered one stands aside: the scripts and the frames the host goes on with are pieces of work of their own. */
		began_on = vm_segment_pause(agent, cover);
		status = window->host.checkpoint(window->host.context);
		vm_segment_resume(agent, cover, began_on);
		if (!covered)
			vm_segment_leave(agent, &call);
	}

cleanup:
	/* Every failure releases the same managed-owner edge. */
	if (registered)
		vm_heap_remove_root(window->realm->heap, &realm_root);

	/* A failed job or host callback remains visible to the page driver. */
	if (status != 0)
		return status;

	/* Succeeded: no reentrant checkpoint ran the same pending work twice. */
	return 0;
}

/*
 * Runs the queued microtasks of a checkpoint and reports a stop; the caller has checked that no script runs.
 */
static int
window_jobs_run(
	struct vm_cover cover,
	struct bind_window *window)
{
	int status;

	/* Observers that wait with no notification queued (its microtask was dropped) get one. */
	status = bind_mutation_requeue(window);
	if (status == 0) {
		/* A job that ran out of memory was said when it ended, and the rest ran: only a worker ends for it. */
		status = vm_run_jobs_covered(cover, window->realm, window_report_job, window_report_job_failure, window);
		if (status == ENOMEM && !window->worker)
			status = 0;
	}

	/* The queue is empty after a run, so no notification microtask is queued any more. */
	bind_mutation_dropped(window, 1);
	if (status != 0) {
		window_report_stop(window, status);
		return status;
	}

	/* Succeeded: the queue is empty. */
	return 0;
}

/*
 * Notes that a task of the window's scripts was asked to end and left with
 * VM_TERMINATED: the microtasks it queued and the rejections it left are
 * dropped, the window is marked for good (its page is not kept for going
 * back) and the console says so once for the task, however many scripts
 * or callbacks of it stopped.
 */
void
bind_window_terminated(
	struct bind_window *window)
{
	uint32_t task;

	/* Nothing the task queued runs (the frames of a page share the queue, and the task). */
	vm_jobs_clear(window->realm->heap);
	bind_mutation_dropped(window, 1);
	window->terminated = 1;

	/* A worker is ended by its page or with it, which is no news: what ends one otherwise is told to its owner. */
	if (window->worker)
		return;

	/* One line for the task. */
	task = vm_heap_task_current(window->realm->heap);
	if (task != 0U && task == window->terminated_task)
		return;
	window->terminated_task = task;
	bind_console(window, BIND_CONSOLE_WARN, "A script was stopped: the page left it or it ran too long");
}

/*
 * Settles how a call into script ended for a caller that goes on with its
 * task: an exception is reported, a task asked to end is noted, and any other
 * error is said as an InternalError naming the callback.  Running out of
 * memory ends the callback of a page as any other error does, but ends a
 * worker (said by the outermost caller only, so that it is said once).
 * Returns 0 to go on, or ENOMEM (a worker's) or VM_TERMINATED, which stop
 * the task.
 */
int
bind_callback_status(
	struct bind_window *window,
	int status,
	const char *name)
{
	unsigned depth;

	/* The callback ended well. */
	if (status == 0)
		return 0;

	/* An exception is reported and cleared. */
	if (status == VM_THROWN) {
		bind_report_exception(window, window->realm->exception);
		window->realm->exception = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* A task asked to end leaves, up to whoever began it. */
	if (status == VM_TERMINATED) {
		bind_window_terminated(window);
		return VM_TERMINATED;
	}

	/* Running out of memory stops a worker; say what it stopped, unless a script around this call is stopped by it too and is said. */
	if (status == ENOMEM && window->worker) {
		depth = vm_script_depth(window->realm->heap);
		if (depth == 0)
			window_report_internal(window, status, name);
		return ENOMEM;
	}

	/* Any other failure ends the callback only; say so. */
	window->realm->exception = VM_VALUE_UNDEFINED;
	window_report_internal(window, status, name);

	/* Succeeded: the task goes on. */
	return 0;
}

/*
 * Reports whether a task of the window's scripts was ever asked to end
 * (bind_window_terminated).
 */
int
bind_window_was_terminated(
	const struct bind_window *window)
{
	/* The mark stays from the first termination. */
	if (window->terminated)
		return 1;

	/* No script of the window was stopped. */
	return 0;
}

/*
 * Reports an uncaught exception to the console ("Uncaught " and the
 * exception's string, then "(at LINE:COLUMN)" in the script it was thrown
 * from when that place is known).
 */
void
bind_report_exception(
	struct bind_window *window,
	vm_value exception)
{
	window_report_exception(window, exception);
}

/*
 * Reports an exception the host made (a module that could not be loaded)
 * as thrown from a place of the document's own: the error event discloses
 * it as it does the exception of an inline script, with the line and column.
 */
void
bind_report_exception_at(
	struct bind_window *window,
	vm_value exception,
	unsigned line,
	unsigned column)
{
	struct vm_script_source *origin;
	struct vm_string *url;
	struct vm_realm *realm;
	struct vm_cell *root;
	size_t mark;
	struct wb_buffer filename;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &exception);

	/* The document's URL names the place. */
	realm = window->realm;
	root = NULL;
	wb_buffer_init(&filename);
	if (window->detached || vm_heap_add_root(realm->heap, &root) != 0)
		goto leave;
	if (bind_document_url(window->document, 0, &filename) != 0)
		goto cleanup;
	url = vm_string_fixed_utf8(realm->heap, wb_buffer_string(&filename), filename.length);
	if (url == NULL)
		goto cleanup;
	root = &url->cell;
	origin = vm_script_source_create(realm->heap, url, NULL, 0);
	if (origin == NULL)
		goto cleanup;
	root = &origin->cell;

	/* The recorded throw place is this one. */
	realm->throw_value = exception;
	realm->throw_source = vm_value_cell(origin);
	realm->throw_line = line;
	realm->throw_column = column;
	window_report_exception(window, exception);

cleanup:
	wb_buffer_release(&filename);
	vm_heap_remove_root(realm->heap, &root);

leave:
	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);
}

/*
 * Reports an error the engine found that no script threw: an error event at the window with the message, the
 * document's URL, line and column 0 and a null error; the console gets the message unless a listener cancels it.
 */
void
bind_report_message(
	struct bind_window *window,
	const char *message)
{
	struct vm_script_source *origin;
	struct vm_string *url;
	struct vm_realm *realm;
	struct vm_cell *root;
	struct wb_buffer filename;
	struct wb_buffer text;
	int saved;
	int canceled;

	/* The document's URL names the place. */
	realm = window->realm;
	root = NULL;
	canceled = 0;
	wb_buffer_init(&filename);
	wb_buffer_init(&text);
	if (window->detached || vm_heap_add_root(realm->heap, &root) != 0)
		goto release;
	if (bind_document_url(window->document, 0, &filename) != 0)
		goto cleanup;
	url = vm_string_fixed_utf8(realm->heap, wb_buffer_string(&filename), filename.length);
	if (url == NULL)
		goto cleanup;
	root = &url->cell;
	origin = vm_script_source_create(realm->heap, url, NULL, 0);
	if (origin == NULL)
		goto cleanup;
	root = &origin->cell;
	if (wb_buffer_append_string(&text, message) != 0)
		goto cleanup;

	/* A report made while an error is being reported is only said on the console. */
	if (!window->reporting_error) {
		saved = window->reporting_error;
		window->reporting_error = 1;
		if (window_report_event(window, VM_VALUE_NULL, vm_value_cell(origin), &text, 0, 0, &canceled) != 0)
			canceled = 0;
		window->reporting_error = saved;
	}
	if (!canceled && !window->detached)
		bind_console(window, BIND_CONSOLE_ERROR, message);

cleanup:
	vm_heap_remove_root(realm->heap, &root);
release:
	wb_buffer_release(&text);
	wb_buffer_release(&filename);
}

/* Retains one managed value without treating immediate values as heap pointers. */
static struct vm_cell *
window_exception_cell(
	vm_value value)
{
	int managed;

	/* A primitive contributes no collector edge. */
	managed = vm_value_is_cell(value);
	if (!managed)
		return NULL;

	/* Succeeded: the caller can protect the actual cell. */
	return vm_value_as_cell(value);
}

/* Reports a real runtime exception while preserving its identity through reentrant script and collection. */
static void
window_report_exception(
	struct bind_window *window,
	vm_value exception)
{
	const struct vm_script_source *script;
	struct vm_realm *realm;
	struct wb_buffer text;
	struct vm_cell *roots[5];
	vm_value saved_exception;
	vm_value saved_throw;
	vm_value saved_source;
	vm_value report_source;
	uint32_t site_line;
	uint32_t site_column;
	uint32_t saved_line;
	uint32_t saved_column;
	char saved_stack[sizeof(realm->throw_stack)];
	const char *stack_setting;
	unsigned index;
	unsigned registered;
	int saved_reporting;
	int promise;
	int known;
	int canceled;
	int told;
	int error;
	size_t mark;
	int dispatched;

	/* Retired contexts cannot execute exception conversion getters or notify listeners. */
	if (window->detached)
		return;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &exception);
	vm_pin_local(window->realm->heap, &report_source);
	vm_pin_local(window->realm->heap, &saved_exception);
	vm_pin_local(window->realm->heap, &saved_source);
	vm_pin_local(window->realm->heap, &saved_throw);

	/* Snapshot native provenance before ToString, listeners or checkpoints can replace pending state. */
	realm = window->realm;
	saved_exception = realm->exception;
	saved_throw = realm->throw_value;
	saved_source = realm->throw_source;
	saved_line = realm->throw_line;
	saved_column = realm->throw_column;
	memcpy(saved_stack, realm->throw_stack, sizeof(saved_stack));
	saved_reporting = window->reporting_error;
	promise = realm->reporting_rejection;
	site_line = 0;
	site_column = 0;
	known = vm_throw_site(realm, exception, &site_line, &site_column);

	/* A stale or unrelated pending trace never grants disclosure to this exception. */
	report_source = VM_VALUE_UNDEFINED;
	if (known)
		report_source = saved_source;

	/* A managed child Window and every suspended value survive removal during arbitrary user conversion. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = window_exception_cell(exception);
	roots[2] = window_exception_cell(saved_exception);
	roots[3] = window_exception_cell(saved_throw);
	roots[4] = window_exception_cell(saved_source);
	registered = 0;
	wb_buffer_init(&text);
	for (index = 0; index < 5U; index++) {
		error = vm_heap_add_root(realm->heap, &roots[index]);
		if (error != 0) {
			bind_console(window, BIND_CONSOLE_ERROR, "Uncaught exception (error reporting could not retain its state)");
			goto cleanup;
		}

		/* Cleanup owns only successfully acquired root slots. */
		registered++;
	}

	/* Reentrant reporting neither dispatches another global error nor recursively converts the same object. */
	window->exception_reports++;
	window->reporting_error = 1;
	realm->exception = VM_VALUE_UNDEFINED;
	realm->throw_value = VM_VALUE_UNDEFINED;
	realm->throw_source = VM_VALUE_UNDEFINED;
	realm->throw_line = 0;
	realm->throw_column = 0;

	/* Promise rejection retains its separate diagnostic path and never becomes a Window error event. */
	if (promise) {
		error = wb_buffer_append_string(&text, "Uncaught (in promise) ");
	} else {
		error = wb_buffer_append_string(&text, "Uncaught ");
	}

	/* Convert once at the outer report; nested reports use a bounded script-free description. */
	if (error == 0) {
		if (window->exception_reports > 1U) {
			error = wb_buffer_append_string(&text, "(an exception reported recursively)");
		} else {
			error = js_exception_text(realm, exception, &text);
		}
	}

	/* Trusted native dispatch does not consult mutable ErrorEvent or dispatchEvent globals. */
	canceled = 0;
	if (error == 0 &&
	    !window->detached &&
	    !promise &&
	    !saved_reporting &&
	    window->exception_reports == 1U) {
		dispatched = window_report_event(window, exception, report_source, &text, site_line, site_column, &canceled);
		if (dispatched != 0)
			canceled = 0;
	}

	/* A worker tells its owner what its global did not cancel; the outermost owner that does not cancel writes it. */
	if (error == 0 &&
	    window->worker &&
	    !window->detached &&
	    !promise &&
	    !canceled &&
	    !saved_reporting &&
	    window->exception_reports == 1U) {
		bind_worker_error(window, &text, report_source, site_line, site_column, &told);
		if (told)
			canceled = 1;
	}

	/*
	 * The console says where the exception was thrown from: the URL of the script it was made in, and the line
	 * and column in it.  Code made at run time, and code of no script the page made (the browser's own, a
	 * timer's string), are "<anonymous>".  This is independent of the ErrorEvent's disclosure.
	 */
	if (error == 0 && known) {
		script = vm_script_source_of(report_source);
		if (script != NULL && script->url != NULL && (script->flags & VM_SOURCE_DYNAMIC) == 0U) {
			error = wb_buffer_append_string(&text, " (at ");
			if (error == 0)
				error = vm_string_to_utf8(script->url, &text);
			if (error == 0)
				error = wb_buffer_printf(&text, ":%u:%u)", (unsigned)site_line, (unsigned)site_column);
		} else {
			error = wb_buffer_printf(&text, " (at <anonymous>:%u:%u)", (unsigned)site_line, (unsigned)site_column);
		}
	}

	/* Optional developer stack text uses the saved original trace, never a listener's newer failure. */
	if (error == 0 && known) {
		stack_setting = getenv("BROWSER_STACK");
		if (stack_setting != NULL)
			error = wb_buffer_printf(&text, " [in %s]", saved_stack);
	}

	/* preventDefault and legacy onerror true suppress only this report's console default. */
	if (!canceled) {
		if (error == 0) {
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&text));
		} else {
			bind_console(window, BIND_CONSOLE_ERROR, "Uncaught exception (error reporting could not allocate storage)");
		}
	}

	/* Suspended pending state returns before roots are released, while consumed throw metadata cannot go stale. */
	realm->exception = saved_exception;
	realm->throw_value = saved_throw;
	realm->throw_source = saved_source;
	realm->throw_line = saved_line;
	realm->throw_column = saved_column;
	memcpy(realm->throw_stack, saved_stack, sizeof(saved_stack));
	if (vm_same_object(saved_throw, exception)) {
		realm->throw_value = VM_VALUE_UNDEFINED;
		realm->throw_source = VM_VALUE_UNDEFINED;
		realm->throw_line = 0;
		realm->throw_column = 0;
		realm->throw_stack[0] = '\0';
	}

	/* Restore the outer dispatch mode even when a listener retired this Window. */
	window->reporting_error = saved_reporting;
	window->exception_reports--;

cleanup:
	/* Both root registration failure and normal report completion release only owned roots. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Temporary diagnostic storage never owns a managed value. */
	wb_buffer_release(&text);

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);
	/* Succeeded: the original exception was notified or retained for the caller's failure cleanup. */
	return;
}

/* Builds and dispatches a genuine trusted ErrorEvent with disclosure tied only to native source metadata. */
static int
window_report_event(
	struct bind_window *window,
	vm_value exception,
	vm_value source,
	const struct wb_buffer *message,
	uint32_t line,
	uint32_t column,
	int *canceled)
{
	struct vm_realm *realm;
	struct vm_cell *event_root;
	const struct vm_script_source *origin;
	struct bind_event *event;
	struct vm_string *type;
	struct vm_string *converted;
	vm_value wrapper;
	vm_value text;
	size_t mark;
	int status;

	/* Only the binding's source metadata, of a script that is not muted, discloses where the error came from. */
	realm = window->realm;
	origin = vm_script_source_of(source);
	if (origin != NULL && (origin->url == NULL || (origin->flags & VM_SOURCE_MUTED) != 0U))
		origin = NULL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &exception);
	vm_pin_local(realm->heap, &text);
	vm_pin_local(realm->heap, &wrapper);

	/* Protect the unpublished event before its message allocation or any listener can collect. */
	event_root = NULL;
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	type = vm_atom_from_ascii(realm->heap, "error");
	if (type == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The native interface and its pristine prototype remain valid after global constructors are replaced. */
	status = bind_event_create(window, BIND_ERROR_EVENT, type, &wrapper, &event);
	if (status != 0)
		goto cleanup;
	event_root = vm_value_as_cell(wrapper);
	event->trusted = 1;
	event->cancelable = 1;

	/* Unknown provenance is conservatively muted instead of guessing from a current script or URL. */
	if (origin == NULL) {
		status = bind_string(realm, "Script error.", &text);
		event->detail = VM_VALUE_NULL;
	} else {
		converted = vm_string_from_utf8(realm->heap, wb_buffer_string(message), message->length);
		status = 0;
		if (converted == NULL) {
			status = ENOMEM;
		} else {
			text = vm_value_cell(converted);
		}

		/* The message retains embedded NUL bytes rather than relying on a C string terminator. */
		event->detail = exception;
		event->error_filename = origin->url;
		vm_heap_barrier_value(realm->heap, &event->cell, exception);
		vm_heap_barrier(realm->heap, &event->cell, origin->url);
		event->error_line = line;
		event->error_column = column;
	}

	/* The event owns its managed message before ordinary EventTarget dispatch invokes script. */
	if (status != 0)
		goto cleanup;
	event->error_message = (struct vm_string *)vm_value_as_cell(text);
	vm_heap_barrier_value(realm->heap, &event->cell, text);
	status = bind_dispatch(window, vm_value_cell(realm->global), wrapper, canceled);

cleanup:
	/* Successful dispatch and all earlier failures share the same event-root lifetime. */
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller knows whether the native report's default was canceled. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes the string of the base URL of the window's document as it is now (the first <base href> against the document's URL),
 * about:blank when it has none.  Returns 0 or ENOMEM.
 */
static int
window_document_base(
	struct bind_window *window,
	struct vm_string **base)
{
	struct net_url url;
	struct wb_buffer text;
	int status;

	/* The base, as the document's URL reflection finds it. */
	wb_buffer_init(&text);
	memset(&url, 0, sizeof(url));
	status = bind_reflection_base(window->document, &url);
	if (status == 0) {
		status = net_url_serialize(&url, 0, &text);
		net_url_release(&url);
	}
	if (status != 0) {
		if (status == ENOMEM) {
			wb_buffer_release(&text);
			return status;
		}
		wb_buffer_clear(&text);
		status = wb_buffer_append_string(&text, "about:blank");
		if (status != 0) {
			wb_buffer_release(&text);
			return status;
		}
	}

	/* The string. */
	*base = vm_string_fixed_utf8(window->realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (*base == NULL)
		return ENOMEM;

	/* Succeeded: the base URL. */
	return 0;
}

/*
 * Compiles real classic source and attaches embedding metadata before the first execution or publication.
 *
 * An inline script's metadata names the Document's URL; an external one's names url, and is muted
 * for the page unless the URL is of the Document's origin.  A script of unknown origin has none.
 * A source that does not compile throws its SyntaxError from the place the parser found, with the same metadata.
 * A script prepared ahead (NULL for none) is compiled in place of the source.
 */
static int
window_run_source(
	struct vm_cover cover,
	struct bind_window *window,
	const uint16_t *source,
	size_t length,
	struct js_prepared *prepared,
	int kind,
	const char *url,
	int trusted,
	int disclosure,
	uint32_t line,
	uint32_t column,
	vm_value *completion)
{
	struct js_syntax_error syntax;
	vm_value metadata;
	vm_value callee;
	vm_value this_value;
	struct vm_realm *realm;
	struct vm_function *function;
	struct vm_script_source *origin;
	struct vm_string *filename;
	struct vm_string *base;
	struct js_program program;
	struct vm_cell *roots[3];
	struct wb_buffer document_url;
	const char *text;
	uint32_t flags;
	size_t mark;
	unsigned index;
	unsigned registered;
	int status;

	/* A retired owner cannot compile or run saved source. */
	*completion = VM_VALUE_UNDEFINED;
	if (window->detached)
		return 0;

	/* Register the managed owner, unpublished function and source cell before any managed allocation. */
	realm = window->realm;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	wb_buffer_init(&document_url);
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only completed registrations belong to this invocation's cleanup. */
		registered++;
	}

	/* Only a script whose origin is known gets source metadata. */
	metadata = VM_VALUE_UNDEFINED;
	if (kind != WINDOW_SCRIPT_UNKNOWN) {
		/* An inline script is named by the Document's URL, rather than its base; an external one by its own. */
		flags = 0;
		text = url;
		if (kind == WINDOW_SCRIPT_INLINE) {
			status = bind_document_url(window->document, 0, &document_url);
			if (status != 0)
				goto cleanup;
			text = wb_buffer_string(&document_url);
		} else if (window_script_muted(window, url, disclosure)) {
			flags = VM_SOURCE_MUTED;
		}

		if (trusted)
			flags |= VM_SOURCE_CSP_TRUSTED;

		/* The newborn metadata remains rooted while it is attached; its URL is copied into fixed storage first. */
		filename = vm_string_fixed_utf8(realm->heap, text, strlen(text));
		if (filename == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[2] = &filename->cell;
		base = NULL;
		if (kind == WINDOW_SCRIPT_EXTERNAL) {
			base = filename;
		} else {
			/* The document's base now: a relative import() in the script resolves against it whatever <base> does later. */
			status = window_document_base(window, &base);
			if (status != 0)
				goto cleanup;
		}
		origin = vm_script_source_create(realm->heap, filename, base, flags);
		if (origin == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[2] = &origin->cell;
		metadata = vm_value_cell(origin);
	}

	/* The script's function, from what was prepared ahead or from the source. */
	if (prepared != NULL) {
		status = js_prepare_compile(realm, prepared, &function, &syntax);
	} else {
		status = js_parse_at(source, length, JS_PARSE_OUTLINE, line, column, &program, &syntax);
		if (status == 0) {
			status = js_compile(realm, &program, &function, &syntax);
			js_program_release(&program);
		}
	}
	if (status == EINVAL) {
		status = window_throw_syntax(realm, &syntax, metadata);
		goto cleanup;
	}
	if (status != 0)
		goto cleanup;
	roots[1] = &vm_function_now(function)->object.cell;

	/* The immutable opaque value is attached before code can create any nested closures. */
	vm_function_now(function)->source = metadata;
	vm_heap_barrier_value(realm->heap, &vm_function_now(function)->object.cell, metadata);

	/* Classic top-level this remains the real Window global, in pinned locals for covered call. */
	mark = vm_pin_enter(realm->heap);
	callee = vm_value_cell(function);
	this_value = vm_value_cell(realm->global);
	vm_pin_argument(realm->heap, &callee);
	vm_pin_argument(realm->heap, &this_value);
	status = vm_function_call_covered(cover, realm, &callee, &this_value, NULL, 0, completion);
	vm_pin_leave(realm->heap, mark);

cleanup:
	/* Both a completed execution and an early parse/compile/allocation failure release temporary owners. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* The compiled closures retain their own metadata after this temporary URL storage is released. */
	wb_buffer_release(&document_url);
	if (status != 0)
		return status;

	/* Succeeded: source ran through the ordinary VM with its actual defining context. */
	return 0;
}

/*
 * Throws the SyntaxError of a classic script that does not compile (what the engine does not support yet
 * included; a RangeError for one that nests too deeply), from the place the parser found in the script
 * whose metadata is given.
 */
static int
window_throw_syntax(
	struct vm_realm *realm,
	const struct js_syntax_error *syntax,
	vm_value metadata)
{
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &metadata);

	/* The error object. */
	status = vm_throw_error(realm, syntax->too_deep ? VM_ERROR_RANGE : VM_ERROR_SYNTAX, syntax->message);
	if (status != VM_THROWN)
		return vm_pin_return(realm->heap, mark, status);

	/* A failure with no place is reported at the script's start. */
	realm->throw_value = realm->exception;
	realm->throw_source = metadata;
	realm->throw_line = 1;
	realm->throw_column = 1;
	if (syntax->line != 0) {
		realm->throw_line = syntax->line;
		realm->throw_column = syntax->column;
	}
	realm->throw_stack[0] = '\0';

	/* Succeeded: the error is the realm's exception. */
	return vm_pin_return(realm->heap, mark, VM_THROWN);
}

/*
 * Tells whether the errors of a script fetched from a URL are muted for the page.  One whose fetch went by
 * way of another origin is (BIND_SCRIPT_MUTED), and one its CORS judgement let the document read is not
 * (BIND_SCRIPT_READABLE).  Any other is muted unless the URL is of the document's origin (a web URL of its
 * tuple, or a local file of the file profile), or is a data: or blob: URL the page made itself.  A URL that
 * does not parse is muted.
 */
static int
window_script_muted(
	struct bind_window *window,
	const char *url,
	int disclosure)
{
	int own;

	/* A script that went out to another origin is muted, wherever it ended. */
	if (disclosure == BIND_SCRIPT_MUTED)
		return 1;

	/* One the response let the document's origin read is told of in full. */
	if (disclosure == BIND_SCRIPT_READABLE)
		return 0;

	/* Its own: what the document's origin owns (a data: or blob: URL too). */
	own = bind_origin_owns_url(&window->origin, url);
	return !own;
}

/*
 * Writes a line of text to the host's console at a level.
 */
void
bind_console(
	struct bind_window *window,
	int level,
	const char *text)
{
	/* A host without a console drops the line. */
	if (window->detached || window->host.console == NULL)
		return;

	/* Hands the line over. */
	window->host.console(window->host.context, level, text, strlen(text));
}

/*
 * The getter of a Window attribute whose value is fixed for the window (the
 * value its function keeps): read on the window or with no receiver, and an
 * illegal invocation on anything else.  Its function is marked
 * VM_FUNCTION_FIXED_VALUE, so a read on its own window takes the value
 * without calling it.
 */
static int
window_global_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	if (this_value != VM_VALUE_UNDEFINED && this_value != VM_VALUE_NULL && !vm_same_object(this_value, vm_value_cell(realm->global))) {
		status = bind_window_of_global(realm, this_value, &window);
		if (status != 0)
			return status;
		if (window == NULL)
			return bind_throw_illegal(realm);
	}
	*result = js_builtin_callee(realm)->data;
	return 0;
}

/* The setter of a [Replaceable] attribute: the window gets an own data property of its name (the key its function keeps) with the value. */
static int
window_global_replace(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value target;
	int status;

	target = this_value;
	if (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL) {
		target = vm_value_cell(realm->global);
	} else if (!vm_same_object(this_value, vm_value_cell(realm->global))) {
		status = bind_window_of_global(realm, this_value, &window);
		if (status != 0)
			return status;
		if (window == NULL)
			return bind_throw_illegal(realm);
	}
	status = vm_define_data(realm, target, js_builtin_callee(realm)->data, js_argument(args, count, 0));
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/*
 * Gives an accessor of the global object the setter of a [Replaceable]
 * attribute, named "set NAME"; its getter stays.  A name that is no accessor
 * there is left as it is.  Returns 0, or an error number (ENOMEM, EIO, or
 * what the lookup returns).
 */
static int
window_make_replaceable(
	struct vm_realm *realm,
	const char *name)
{
	struct vm_property property;
	struct vm_function *setter;
	vm_value accessor;
	char function_name[80];
	vm_value key;
	int printed;
	int found;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &accessor);

	/* The accessor the name has. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	found = vm_object_get_own(realm->heap, realm->global, key, &property);
	if (found < 0) {
		error = -found;
		return vm_pin_return(realm->heap, mark, error);
	}
	if (found == 0 || (property.attributes & VM_PROPERTY_ACCESSOR) == 0U)
		return vm_pin_return(realm->heap, mark, 0);
	accessor = *property.value;

	/* The setter, which keeps the name, takes the place of the accessor's own. */
	printed = snprintf(function_name, sizeof(function_name), "set %s", name);
	if (printed < 0 || (size_t)printed >= sizeof(function_name))
		return vm_pin_return(realm->heap, mark, EIO);
	error = js_builtin_function(realm, function_name, 1, window_global_replace, NULL, &setter);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	setter->data = key;
	vm_heap_barrier_value(realm->heap, &setter->object.cell, key);
	vm_accessor_of(accessor)->setter = vm_value_cell(setter);
	vm_heap_barrier(realm->heap, vm_value_as_cell(accessor), setter);

	/* Succeeded: the attribute can be replaced. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Puts a Window attribute whose value is fixed for the window on its global
 * object: an enumerable accessor (configurable unless attributes leaves it
 * out) with a getter named "get NAME" that gives the value and, for a
 * [Replaceable] one, a setter named "set NAME" that replaces it.  Returns 0,
 * or the errno of the step that failed (ENOMEM, EIO, or what keeping a root
 * or putting the property returns).
 */
int
bind_window_global_value(
	struct vm_realm *realm,
	const char *name,
	vm_value value,
	uint32_t attributes,
	int replaceable)
{
	struct vm_function *getter;
	struct vm_accessor *accessor;
	struct vm_cell *roots[2];
	char function_name[80];
	unsigned registered;
	int printed;
	size_t mark;
	int error;

	/* The value is kept while the functions are made. */
	registered = 0U;
	roots[0] = vm_value_is_cell(value) ? vm_value_as_cell(value) : NULL;
	error = vm_heap_add_root(realm->heap, &roots[0]);
	if (error != 0)
		return error;
	registered++;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);

	/* The getter keeps the value. */
	printed = snprintf(function_name, sizeof(function_name), "get %s", name);
	if (printed < 0 || (size_t)printed >= sizeof(function_name)) {
		error = EIO;
		goto cleanup;
	}
	error = js_builtin_function(realm, function_name, 0, window_global_get, NULL, &getter);
	if (error != 0)
		goto cleanup;
	getter->data = value;
	vm_heap_barrier_value(realm->heap, &getter->object.cell, value);
	getter->object.reserved |= VM_FUNCTION_FIXED_VALUE;
	roots[1] = &getter->object.cell;
	error = vm_heap_add_root(realm->heap, &roots[1]);
	if (error != 0)
		goto cleanup;
	registered++;

	/* The accessor as the window's property. */
	accessor = vm_accessor_create(realm->heap, vm_value_cell(getter), VM_VALUE_UNDEFINED);
	if (accessor == NULL) {
		error = ENOMEM;
		goto cleanup;
	}
	error = js_builtin_value(realm, realm->global, name, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | attributes);
	if (error != 0)
		goto cleanup;

	/* A [Replaceable] one gets its setter. */
	if (replaceable)
		error = window_make_replaceable(realm, name);

cleanup:
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return error;
}

/*
 * Reports the live window whose global object an object is (the window's
 * document still has it as its view), or NULL; nothing of the page runs.
 */
struct bind_window *
bind_window_of_object(
	const struct vm_object *object)
{
	const struct vm_realm *realm;
	struct bind_window *window;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_const_object_now(object);

	if (object->native_operations != &window_named_native || !vm_value_is_cell(object->internal))
		return NULL;
	realm = (const struct vm_realm *)vm_value_as_cell(object->internal);
	if (!vm_same_object_at(realm->global, object))
		return NULL;
	window = realm->host;
	if (window == NULL || window->document == NULL || window->document->view != window)
		return NULL;
	return window;
}

/*
 * Reports whether an object is a Window global object, whether its document
 * is still live or detached; nothing of the page runs.
 */
int
bind_window_is_global(
	const struct vm_object *object)
{
	/* The object in use: the caller may have one that was replaced. */
	object = vm_const_object_now(object);

	/* Only Window globals carry the window named-access operations. */
	if (object->native_operations != &window_named_native)
		return 0;

	/* Succeeded: the object is a Window global. */
	return 1;
}

/*
 * Reports the window a realm is the global object of.
 */
struct bind_window *
bind_window_of(
	struct vm_realm *realm)
{
	/* The realm keeps it as its host's data. */
	return realm->host;
}

/*
 * The window whose script asked for what a native of the realm does (HTML's incumbent): the window of the innermost
 * page's script that runs, else of the script that queued the callback that runs, else of the realm that called the
 * native, and the realm's own window when that is no other window's.  A built-in or the browser's own code between the
 * script and the native does not change it.
 */
struct bind_window *
bind_window_incumbent(
	struct vm_realm *realm)
{
	struct vm_realm *incumbent;

	incumbent = vm_incumbent_realm(realm->heap);
	if (incumbent == NULL)
		incumbent = realm->caller;
	if (incumbent != NULL && incumbent != realm && incumbent->host != NULL)
		return bind_window_of(incumbent);
	return bind_window_of(realm);
}

/*
 * Sets the name of a window that no frame element holds the name of.
 */
int
bind_window_set_target_name(
	struct bind_window *window,
	const char *utf8,
	size_t length)
{
	struct vm_string *name;

	/* The name is the string of the bytes given. */
	name = vm_string_from_utf8(window->realm->heap, utf8, length);
	if (name == NULL)
		return ENOMEM;

	/* Succeeded: the window has its name. */
	window->target_name = name;
	return 0;
}

/*
 * Appends the name of a window that no frame element holds the name of, as
 * UTF-8, to out (nothing for a window without one).  Returns 0 or ENOMEM.
 */
int
bind_window_target_name(
	const struct bind_window *window,
	struct wb_buffer *out)
{
	/* A window without a name appends nothing. */
	if (window->target_name == NULL)
		return 0;

	/* Succeeded or not: the string's UTF-8 form is appended. */
	return vm_string_to_utf8(window->target_name, out);
}

/*
 * Makes the interfaces and the window's own properties on the global
 * object.
 */
int
bind_window_install(
	struct bind_window *window)
{
	vm_value constructors;
	struct vm_object *made;
	struct vm_object *properties;
	struct vm_object *global;
	struct vm_object *anchor;
	size_t name;
	size_t mark;
	int index;
	int error;

	/* The interfaces' prototypes take values made later, so the realm has their maker first. */
	bind_surface_begin(window->realm);

	/* An array, which no script sees, keeps the interface objects by their index until the window's own tables are made. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &constructors);
	error = bind_array_create(window->realm, &made);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	constructors = vm_value_cell(made);

	/* The interfaces, parents first. */
	for (index = 0; index < BIND_INTERFACES; index++) {
		error = window_make_interface(window, index, &constructors);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* The isTrusted accessor each event has of its own. */
	error = bind_event_install(window);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The global object is a Window, whose prototype chain passes through the WindowProperties object. */
	properties = vm_object_create(window->realm->heap, window->prototypes[BIND_EVENT_TARGET]);
	if (properties == NULL)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	vm_object_put_prototype(window->realm->heap, vm_object_now(window->prototypes[BIND_WINDOW]), properties);
	error = bind_define_tag(window->realm, properties, "WindowProperties");
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	vm_object_put_prototype(window->realm->heap, vm_object_now(window->realm->global), window->prototypes[BIND_WINDOW]);

	/* Its own properties: window, self, document and the console. */
	error = window_define_globals(window);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The attributes a page may replace. */
	for (name = 0; name < sizeof(window_replaceable_names) / sizeof(window_replaceable_names[0]); name++) {
		error = window_make_replaceable(window->realm, window_replaceable_names[name]);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* The global object can find its owning realm during live named lookup. */
	global = vm_object_now(window->realm->global);
	global->internal = vm_value_cell(window->realm);
	vm_heap_barrier(window->realm->heap, &global->cell, window->realm);
	anchor = vm_object_now(window->realm->anchor);
	anchor->internal = vm_value_cell(window->realm);
	vm_heap_barrier(window->realm->heap, &anchor->cell, window->realm);
	global->native_operations = &window_named_native;

	/* A string name finds a stored property of the window before it asks the document. */
	global->flags |= VM_OBJECT_STRINGS_ORDINARY_FIRST;

	/* The names the global object holds without the prelude, as values made when a page first uses them, and the order of all of its names. */
	error = bind_surface_install(window, &constructors);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* DOMRect inherits from DOMRectReadOnly, which the table made at once. */
	error = bind_geometry_inherit(window, &constructors);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The crypto object takes the prototype of the interface Crypto, now that the table has made it. */
	error = bind_subtle_install(window);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The global object and the prototypes grew as they were filled. */
	vm_realm_follow(window->realm);

	/* Succeeded: the window is installed. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Exposes the index-th frame of the document as a getter that keeps the index (making the frame's window can run the
 * prelude, which this may not), and the names of the window's named access: a frame of the name, then the elements
 * that have it as an id or a name (bind_window_named_items).  No name hides a property of the window or of a
 * prototype of it.
 */
static int
window_named_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct vm_realm *realm;
	struct bind_window *window;
	struct vm_string *name;
	struct vm_function *setter;
	struct vm_function *made;
	struct vm_accessor *accessor;
	vm_value object_value;
	vm_value getter;
	size_t mark;
	int indexed;
	int found;
	int hidden;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* Only an index and a name can stand for anything of the document. */
	if (!vm_value_is_cell(object->internal))
		return 0;
	indexed = vm_value_is_int32(key) && vm_value_as_int32(key) >= 0;
	name = NULL;
	if (!indexed) {
		if (!vm_value_is_string(key))
			return 0;
		name = (struct vm_string *)vm_value_as_cell(key);
		if (name->length == 0U)
			return 0;

		/* A stored property of the window comes first. */
		found = vm_object_get_own_ordinary(object, key, property);
		if (found != 0)
			return found < 0 ? found : 0;
	}

	/* The window, while it shows a document. */
	object = vm_object_now(object);
	realm = (struct vm_realm *)vm_value_as_cell(object->internal);
	window = bind_window_of(realm);
	if (window == NULL || window->detached || window->document == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &getter);
	vm_pin_argument(realm->heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* Nothing is found yet: what the look at the stored properties left goes. */
	property->holder = NULL;
	property->value = NULL;

	/* An index of a frame is an accessor that finds the frame's window (one past the frames may be the id or the name of an element, as a name is). */
	if (indexed && (unsigned)vm_value_as_int32(key) < bind_window_frame_count(window)) {
		status = js_builtin_function(realm, "", 0, window_frame_get, NULL, &made);
		if (status != 0) {
			status = -status;
			return vm_pin_return(realm->heap, mark, status);
		}
		getter = vm_value_cell(made);
		made->data = key;
		accessor = vm_accessor_create(realm->heap, getter, VM_VALUE_UNDEFINED);
		if (accessor == NULL)
			return vm_pin_return(realm->heap, mark, -ENOMEM);
		property->temporary = vm_value_cell(accessor);
		property->holder = vm_object_of(object_value);
		property->value = &property->temporary;
		property->attributes = VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
		return vm_pin_return(realm->heap, mark, 1);
	}

	/* A frame of the name comes before an element of it; it is an accessor, for the frame's window may take a context made now. */
	if (!indexed && bind_window_frame_named(window, name) != NULL) {
		hidden = window_named_hidden(vm_object_of(object_value), key);
		if (hidden)
			return vm_pin_return(realm->heap, mark, 0);

		/* The two functions, which know the name. */
		status = js_builtin_function(realm, "", 0, window_frame_named_get, NULL, &made);
		if (status != 0) {
			status = -status;
			return vm_pin_return(realm->heap, mark, status);
		}
		getter = vm_value_cell(made);
		made->data = key;
		status = js_builtin_function(realm, "", 1, window_global_replace, NULL, &setter);
		if (status != 0) {
			status = -status;
			return vm_pin_return(realm->heap, mark, status);
		}
		setter->data = key;
		accessor = vm_accessor_create(realm->heap, getter, vm_value_cell(setter));
		if (accessor == NULL)
			return vm_pin_return(realm->heap, mark, -ENOMEM);
		property->temporary = vm_value_cell(accessor);
		property->holder = vm_object_of(object_value);
		property->value = &property->temporary;
		property->attributes = VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE;
		return vm_pin_return(realm->heap, mark, 1);
	}

	/* The elements that have the name, as an element or a list of several. */
	found = bind_window_named_items(window, key, &property->temporary);
	if (found <= 0)
		return vm_pin_return(realm->heap, mark, found);
	hidden = window_named_hidden(vm_object_of(object_value), key);
	if (hidden)
		return vm_pin_return(realm->heap, mark, 0);

	/* Succeeded: the window holds it as a property a page may write over. */
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE;
	return vm_pin_return(realm->heap, mark, 1);
}

/* Tells whether a prototype of the window has a property of the key; nothing of the page runs. */
static int
window_named_hidden(
	const struct vm_object *global,
	vm_value key)
{
	struct vm_object *holder;
	struct vm_property own;
	int found;

	/* The object in use: the caller may have one that was replaced. */
	global = vm_const_object_now(global);

	/* Each object above the window, by its stored properties only. */
	for (holder = vm_object_prototype(global); holder != NULL; holder = vm_object_prototype(vm_object_now(holder))) {
		found = vm_object_get_own_ordinary(holder, key, &own);
		if (found != 0)
			return 1;
	}

	/* Succeeded: no prototype has it. */
	return 0;
}

/* Lists the indices of the document's frames first among the window's own keys. */
static int
window_frame_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct bind_window *window;
	unsigned count;
	unsigned index;
	vm_value key;
	int error;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	UNUSED_PARAMETER(heap);
	if (!vm_value_is_cell(object->internal))
		return 0;
	window = bind_window_of((struct vm_realm *)vm_value_as_cell(object->internal));
	count = window != NULL ? bind_window_frame_count(window) : 0U;
	for (index = 0; index < count; index++) {
		key = vm_value_int32((int32_t)index);
		error = wb_vector_push(keys, &key);
		if (error != 0)
			return error;
	}
	return 0;
}

/* The getter of window[n]: the n-th frame of the realm's window as that window sees it (undefined: none now). */
static int
window_frame_get(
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
	if (window == NULL)
		return 0;
	return bind_window_frame_at(realm, window, window, (unsigned)vm_value_as_int32(js_builtin_callee(realm)->data), result);
}

/* The getter of a window's named property that a frame of the name gives: that frame's window as the window sees it (undefined when the frame is gone). */
static int
window_frame_named_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *name;
	struct dom_element *element;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	name = (struct vm_string *)vm_value_as_cell(js_builtin_callee(realm)->data);
	element = bind_window_frame_named(window, name);
	if (element == NULL)
		return 0;
	return bind_window_frame_view(realm, window, window, element, result);
}

/* Refuses the definition of every array index, a frame's or not; other keys are defined as usual. */
static int
window_index_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	uint32_t index;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(object);
	UNUSED_PARAMETER(descriptor);
	*done = 0;
	*handled = bind_legacy_index_key(key, &index);
	return 0;
}

/* Refuses to delete the index of a frame the window has now; any other array index has nothing to delete. */
static int
window_index_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct bind_window *window;
	uint32_t index;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	UNUSED_PARAMETER(heap);
	*handled = bind_legacy_index_key(key, &index);
	if (!*handled)
		return 0;
	window = vm_value_is_cell(vm_object_now(object)->internal) ? bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(object)->internal)) : NULL;
	*deleted = window == NULL || index >= bind_window_frame_count(window);
	return 0;
}

/* Refuses to make the window non-extensible, as the WindowProxy does (Object.freeze and seal then throw). */
static int
window_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);
	*allowed = 0;
	return 0;
}

/* Finds the parent of an interface, or BIND_NO_PARENT for a root or an interface out of range. */
int
bind_interface_parent(
	int interface)
{
	/* An index outside the table has no parent. */
	if (interface < 0 || interface >= BIND_INTERFACES)
		return BIND_NO_PARENT;

	/* The table says which interface this one extends. */
	return window_interfaces[interface]->parent;
}

/*
 * Throws the TypeError of a method called on an object of the wrong kind.
 */
int
bind_throw_illegal(
	struct vm_realm *realm)
{
	int status;

	/* The error browsers throw. */
	status = vm_throw_type_error(realm, "Illegal invocation");

	/* Reports the throw. */
	return status;
}

/*
 * Throws the TypeError of an interface that cannot be constructed (and of
 * any interface object called without new).
 */
int
bind_illegal_constructor(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The error browsers throw. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_throw_type_error(realm, "Illegal constructor");

	/* Reports the throw. */
	return status;
}

/*
 * Makes a string value from ASCII text.
 */
int
bind_string(
	struct vm_realm *realm,
	const char *ascii,
	vm_value *value)
{
	struct vm_string *string;

	/* The string's cell. */
	string = vm_string_from_latin1(realm->heap, (const unsigned char *)ascii, strlen(ascii));
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the value is the string. */
	*value = vm_value_cell(string);
	return 0;
}

/*
 * Makes a string value from UTF-16 code units.
 */
int
bind_units(
	struct vm_realm *realm,
	const uint16_t *units,
	size_t length,
	vm_value *value)
{
	struct vm_string *string;

	/* The string's cell. */
	string = vm_string_from_units(realm->heap, units, length);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the value is the string. */
	*value = vm_value_cell(string);
	return 0;
}

/*
 * Converts an argument to a string that is never moved (WebIDL's DOMString),
 * for a C structure that keeps it for long and for a DOM function that takes
 * one: an atom and a string made to stay are themselves, and any other is
 * copied.  Nothing else keeps the copy: the caller keeps it alive (vm_keep)
 * across a call that may collect.  Code that only reads the characters calls
 * bind_value_to_units or bind_value_to_string.
 */
int
bind_to_string(
	struct vm_realm *realm,
	vm_value value,
	struct vm_string **string)
{
	struct vm_string *fixed;
	vm_value converted;
	size_t mark;
	int status;

	/* JavaScript's ToString, whose string may move, and one that stays. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &converted);
	fixed = NULL;
	status = vm_value_to_string(realm, value, &converted);
	if (status == 0)
		fixed = vm_string_fix(realm->heap, converted);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;
	if (fixed == NULL)
		return ENOMEM;

	/* Succeeded: the string is converted. */
	*string = fixed;
	return 0;
}

/*
 * Converts an argument to a string (WebIDL's DOMString) that may move: string
 * is a slot the caller has pinned, and its characters are read with vm_text_of
 * until the next call that may collect.
 */
int
bind_value_to_string(
	struct vm_realm *realm,
	vm_value value,
	vm_value *string)
{
	int status;

	/* JavaScript's ToString. */
	status = vm_value_to_string(realm, value, string);
	if (status != 0)
		return status;

	/* Succeeded: the slot holds the string. */
	return 0;
}

/*
 * Converts an argument to a string (WebIDL's DOMString) and appends its
 * characters to units, for a caller that needs the characters alone.  The
 * caller releases the units, on a failure too.
 */
int
bind_value_to_units(
	struct vm_realm *realm,
	vm_value value,
	struct wb_units *units)
{
	vm_value string;
	size_t mark;
	int status;

	/* The string, for as long as its characters are copied. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &string);
	status = vm_value_to_string(realm, value, &string);
	if (status == 0)
		status = vm_text_append_units(vm_text_of(string), units);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the characters are at the end of the units. */
	return 0;
}

/*
 * Converts an argument to a string and interns it, folded to ASCII lower
 * case when lower is set (an HTML element's name or attribute name).
 */
int
bind_to_atom(
	struct vm_realm *realm,
	vm_value value,
	int lower,
	struct vm_string **atom)
{
	struct vm_string *string;
	struct wb_units units;
	uint16_t unit;
	size_t index;
	int status;

	/* The string. */
	status = vm_to_string(realm, value, &string);
	if (status != 0)
		return status;

	/* Its units, folded when asked. */
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* Folds A to Z to a to z (other characters stay). */
	for (index = 0; lower && index < units.length; index++) {
		unit = units.data[index];
		if (unit >= 'A' && unit <= 'Z')
			units.data[index] = (uint16_t)(unit + 0x20U);
	}

	/* The atom. */
	*atom = vm_atom_from_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (*atom == NULL)
		return ENOMEM;

	/* Succeeded: the atom is found or made. */
	return 0;
}

/*
 * Reads a member of an options dictionary (an object, or undefined for
 * none): *present says whether it is there and not undefined.
 */
int
bind_get_option(
	struct vm_realm *realm,
	vm_value options,
	const char *name,
	int *present,
	vm_value *value)
{
	vm_value key;
	int is_object;
	int status;

	/* Absent unless the dictionary has it. */
	*present = 0;
	*value = VM_VALUE_UNDEFINED;
	is_object = vm_value_is_object(options);
	if (!is_object)
		return 0;

	/* The member's value. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_get(realm, options, key, value);
	if (status != 0)
		return status;

	/* Succeeded: the member is read. */
	if (*value != VM_VALUE_UNDEFINED)
		*present = 1;
	return 0;
}

/*
 * Defines a WebIDL operation (of an interface, a namespace or the global
 * object): a native method, enumerable, writable and configurable.
 */
int
bind_define_operation(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	unsigned length,
	vm_native method)
{
	struct vm_function *function;
	vm_value object_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* The function. */
	error = js_builtin_function(realm, name, length, method, NULL, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The property. */
	error = js_builtin_value(realm, vm_object_of(object_value), name, vm_value_cell(function), JS_BUILTIN_METHOD | VM_PROPERTY_ENUMERABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the operation is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Publishes an object's Symbol.toStringTag label while retaining the newborn string through allocation. */
int
bind_define_tag(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name)
{
	struct vm_cell *root;
	vm_value label;
	vm_value key;
	vm_value object_value;
	size_t mark;
	int status;

	/* Register an empty root before creating the tag text. */
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &label);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* The native interface label is descriptive and supplies no receiver branding. */
	status = bind_string(realm, name, &label);
	if (status == 0) {
		root = vm_value_as_cell(label);
		key = vm_symbol_key(realm, VM_SYMBOL_TO_STRING_TAG);
		status = vm_object_define(realm->heap, vm_object_of(object_value), key, label, VM_PROPERTY_CONFIGURABLE);
	}

	/* Both publication and failure release the same temporary root. */
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: Object.prototype.toString observes the native interface label. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes one interface's object and prototype from its table. */
static int
window_make_interface(
	struct bind_window *window,
	int index,
	const vm_value *constructors)
{
	const struct bind_interface *table;
	const struct bind_attribute *attribute;
	const struct bind_operation *operation;
	const struct bind_constant *constant;
	struct vm_realm *realm;
	struct vm_object *parent;
	vm_value prototype;
	vm_value target;
	vm_value constructor;
	vm_native construct;
	uint32_t flags;
	struct vm_function *made;
	size_t mark;
	int error;

	/* The prototype inherits from the parent's, or from Object.prototype. */
	table = window_interfaces[index];
	realm = window->realm;
	parent = realm->object_prototype;
	if (table->parent != BIND_NO_PARENT)
		parent = window->prototypes[table->parent];

	/* DOMException's inherits from Error.prototype, when the realm has it. */
	if (index == BIND_DOM_EXCEPTION && realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE] != NULL)
		parent = realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE];

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &target);

	/* The Window retains each newly allocated interface prototype immediately. */
	prototype = vm_value_cell(vm_object_create(realm->heap, parent));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	window->prototypes[index] = vm_object_of(prototype);

	/* The Window interface is the global one: its attributes, operations and handlers are the global object's own properties. */
	target = vm_value_cell(vm_object_of(prototype));
	if (index == BIND_WINDOW)
		target = vm_value_cell(realm->global);

	/* The attributes, accessors on the prototype, enumerable and configurable as WebIDL's are. */
	for (attribute = table->attributes; attribute != NULL && attribute->name != NULL; attribute++) {
		flags = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;

		/* The window's top cannot be redefined or deleted: it is [LegacyUnforgeable]. */
		if (index == BIND_WINDOW && strcmp(attribute->name, "top") == 0)
			flags = VM_PROPERTY_ENUMERABLE;
		error = js_builtin_accessor_flags(realm, vm_object_of(target), attribute->name, attribute->getter, attribute->setter, flags);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The members of the window that are not enumerable, or that need state of their own. */
	if (index == BIND_WINDOW) {
		error = bind_window_legacy_install(window);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Every interface prototype supplies its WebIDL class label. */
	error = bind_define_tag(realm, vm_object_of(prototype), table->name);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The operations, methods on the prototype, enumerable, writable and configurable as WebIDL's are. */
	for (operation = table->operations; operation != NULL && operation->name != NULL; operation++) {
		error = bind_define_operation(realm, vm_object_of(target), operation->name, operation->length, operation->method);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* HTML elements, the document and the window have the event handler attributes (the body and frameset elements the window's). */
	if (index == BIND_HTML_ELEMENT ||
	    index == BIND_SVG_ELEMENT ||
	    index == BIND_MATHML_ELEMENT ||
	    index == BIND_DOCUMENT ||
	    index == BIND_WINDOW ||
	    index == BIND_HTML_BODY_ELEMENT ||
	    index == BIND_HTML_FRAME_SET_ELEMENT ||
	    index == BIND_SHADOW_ROOT) {
		error = bind_define_handlers(window, vm_object_of(target), index);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The members that only reflect a content attribute, made when first read (the window has none). */
	if (index != BIND_WINDOW) {
		error = bind_define_reflections(window, vm_object_of(target), index);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The interface object: new runs the interface's constructor, or throws like a call does. */
	construct = table->construct;
	if (construct == NULL)
		construct = bind_illegal_constructor;
	error = js_builtin_constructor(realm, table->name, table->length, bind_illegal_constructor, construct, vm_object_of(prototype), &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	constructor = vm_value_cell(made);
	error = vm_object_define(realm->heap, vm_object_of(*constructors), vm_value_int32((int32_t)index), constructor, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The interface object inherits from its parent's (Object.getPrototypeOf(HTMLElement) is Element). */
	if (table->parent != BIND_NO_PARENT) {
		vm_object_put_prototype(realm->heap, vm_object_of(constructor), vm_object_of(vm_object_elements(vm_object_of(*constructors))[table->parent]));
	}

	/* The constants, on both the interface object and the prototype. */
	for (constant = table->constants; constant != NULL && constant->name != NULL; constant++) {
		error = js_builtin_value(realm, vm_object_of(constructor), constant->name, vm_value_int32(constant->value), VM_PROPERTY_ENUMERABLE);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		error = js_builtin_value(realm, vm_object_of(prototype), constant->name, vm_value_int32(constant->value), VM_PROPERTY_ENUMERABLE);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the interface is on the global object. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Defines the global object's own properties: window, self, document and console. */
static int
window_define_globals(
	struct bind_window *window)
{
	struct vm_realm *realm;
	vm_value document;
	size_t mark;
	int error;

	/* window cannot be changed; self can be replaced. */
	realm = window->realm;
	error = bind_window_global_value(realm, "window", vm_value_cell(realm->global), 0, 0);
	if (error != 0)
		return error;
	error = bind_window_global_value(realm, "self", vm_value_cell(realm->global), VM_PROPERTY_CONFIGURABLE, 1);
	if (error != 0)
		return error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &document);

	/* document cannot be changed either. */
	error = bind_wrap(window, &window->document->node, &document);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = bind_window_global_value(realm, "document", document, 0, 0);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The console namespace. */
	error = window_make_console(window);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* navigator, screen, performance, location, Image and the window's plain properties. */
	error = bind_environment_install(window);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* DOMRect's members. */
	error = bind_geometry_install(window);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* trustedTypes. */
	error = bind_trusted_install(window);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* scheduler. */
	error = bind_scheduler_install(window);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The callback-interface namespace supplies unsigned traversal constants. */
	error = bind_traversal_install(window);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The inline style's accessors. */
	error = bind_style_install(window);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the window's properties are defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes the console object with its methods and puts it on the global object. */
static int
window_make_console(
	struct bind_window *window)
{
	struct vm_realm *realm;
	vm_value console;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &console);

	/* The namespace object. */
	realm = window->realm;
	console = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (console == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	window->console = vm_object_of(console);

	/* Its methods, one per level. */
	error = bind_define_operation(realm, vm_object_of(console), "log", 0, window_console_log);
	if (error == 0)
		error = bind_define_operation(realm, vm_object_of(console), "info", 0, window_console_info);
	if (error == 0)
		error = bind_define_operation(realm, vm_object_of(console), "warn", 0, window_console_warn);
	if (error == 0)
		error = bind_define_operation(realm, vm_object_of(console), "error", 0, window_console_error);
	if (error == 0)
		error = bind_define_operation(realm, vm_object_of(console), "debug", 0, window_console_debug);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Its tag names the namespace. */
	error = bind_define_tag(realm, vm_object_of(console), "console");
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The global property. */
	error = js_builtin_value(realm, realm->global, "console", console, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: the console is defined. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Writes a console method's arguments as one line at a level: their strings, a space between them. */
static int
window_console_write(
	struct vm_realm *realm,
	int level,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer line;
	struct vm_string *string;
	struct vm_object *object;
	struct vm_cell *cell;
	vm_value key;
	vm_value stack;
	unsigned index;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &key);
	vm_pin_local(realm->heap, &stack);

	/* Each argument's string, a space between them. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	wb_buffer_init(&line);
	for (index = 0; index < count; index++) {
		/* An error is written as its stack (the error's string and where it was made), when it has one. */
		string = NULL;
		status = 0;
		is_object = vm_value_is_object(args[index]);
		if (is_object) {
			object = vm_object_of(args[index]);
			if (object->kind == VM_KIND_ERROR) {
				key = vm_key_from_ascii(realm->heap, "stack");
				if (key == VM_VALUE_EMPTY)
					status = ENOMEM;
				if (status == 0)
					status = vm_get(realm, args[index], key, &stack);

				/* A stack that throws when read is not the error's text: it is written by its string, and the throw ends. */
				if (status == VM_THROWN) {
					realm->exception = VM_VALUE_UNDEFINED;
					status = 0;
					stack = VM_VALUE_UNDEFINED;
				}
				if (status == 0 && vm_value_is_string(stack))
					string = (struct vm_string *)vm_value_as_cell(stack);
			}
		}

		/* A symbol, which has no string of its own, by its description. */
		if (vm_value_is_cell(args[index])) {
			cell = vm_value_as_cell(args[index]);
			if (cell->type == &vm_symbol_type) {
				status = js_symbol_descriptive_string(realm, (struct vm_symbol *)cell, &key);
				if (status == 0)
					string = (struct vm_string *)vm_value_as_cell(key);
			}
		}

		/* Any other argument, and an error without a stack, by its string. */
		if (status == 0 && string == NULL)
			status = vm_to_string(realm, args[index], &string);

		/* An object without a string (one with no prototype, or whose toString throws) is written all the same: a line for the developer throws nothing at the page. */
		if (status == VM_THROWN) {
			realm->exception = VM_VALUE_UNDEFINED;
			status = 0;
			string = vm_string_from_utf8(realm->heap, "[object Object]", 15);
			if (string == NULL)
				status = ENOMEM;
		}
		if (status == 0 && index > 0)
			status = wb_buffer_append_string(&line, " ");
		if (status == 0 && line.length < WINDOW_CONSOLE_MAX)
			status = vm_string_to_utf8(string, &line);
		if (status != 0) {
			wb_buffer_release(&line);
			return vm_pin_return(realm->heap, mark, status);
		}
	}

	/* The line goes to the host. */
	bind_console(window, level, wb_buffer_string(&line));
	wb_buffer_release(&line);

	/* Succeeded: the console methods return undefined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Writes a line at the log level (console.log). */
static int
window_console_log(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The line at its level. */
	status = window_console_write(realm, BIND_CONSOLE_LOG, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the line is written. */
	return 0;
}

/* Writes a line at the info level (console.info). */
static int
window_console_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The line at its level. */
	status = window_console_write(realm, BIND_CONSOLE_INFO, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the line is written. */
	return 0;
}

/* Writes a line at the warning level (console.warn). */
static int
window_console_warn(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The line at its level. */
	status = window_console_write(realm, BIND_CONSOLE_WARN, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the line is written. */
	return 0;
}

/* Writes a line at the error level (console.error). */
static int
window_console_error(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The line at its level. */
	status = window_console_write(realm, BIND_CONSOLE_ERROR, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the line is written. */
	return 0;
}

/* Writes a line at the debug level (console.debug). */
static int
window_console_debug(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The line at its level. */
	status = window_console_write(realm, BIND_CONSOLE_DEBUG, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the line is written. */
	return 0;
}

/* Queues a function as a microtask (queueMicrotask). */
static int
window_queue_microtask(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value callback;
	int callable;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The argument must be a function. */
	*result = VM_VALUE_UNDEFINED;
	callback = js_argument(args, count, 0);
	callable = vm_value_is_callable(callback);
	if (!callable) {
		status = vm_throw_type_error(realm, "Failed to execute 'queueMicrotask': parameter 1 is not of type 'Function'.");
		return status;
	}

	/* The job: the function, called with undefined. */
	status = vm_enqueue_job(realm, callback, VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the microtask waits for the next checkpoint. */
	return 0;
}

/*
 * Reads the transfer list of a postMessage call: the list of its third argument, or the transfer option of its options;
 * undefined when there is none.  The options are read in the realm of the script that asked.
 */
static int
window_message_transfer(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	vm_value *list)
{
	int present;
	int status;

	/* The list given by itself, else the one of the options. */
	*list = VM_VALUE_UNDEFINED;
	if (count >= 3U && vm_value_is_object(js_argument(args, count, 2))) {
		*list = js_argument(args, count, 2);
	} else if (count >= 2U && vm_value_is_object(js_argument(args, count, 1))) {
		/* The options overload: the transfer option, or (the second argument itself being the list) an array. */
		status = bind_get_option(realm, js_argument(args, count, 1), "transfer", &present, list);
		if (status != 0)
			return status;
		if (!present)
			*list = VM_VALUE_UNDEFINED;
	}

	/* Succeeded: the list, or none. */
	return 0;
}

/*
 * Tells whether a message to a window of the sender's own origin has to be written and read back.  Only a primitive
 * other than a symbol, sent with no transfer list or an empty array, is the same in both windows and goes as it is.
 */
static int
window_message_needs_copy(
	struct vm_realm *realm,
	vm_value value,
	vm_value list,
	int *needs)
{
	vm_value length;
	size_t mark;
	int is_object;
	int is_symbol;
	int status;

	/* An object is copied, and a symbol is the writer's to refuse. */
	*needs = 1;
	is_object = vm_value_is_object(value);
	is_symbol = 0;
	if (vm_value_is_cell(value))
		is_symbol = vm_value_as_cell(value)->type == &vm_symbol_type;
	if (is_object || is_symbol)
		return 0;

	/* A primitive with no list goes as it is; what is no array is the writer's to read. */
	if (list == VM_VALUE_UNDEFINED || list == VM_VALUE_NULL) {
		*needs = 0;
		return 0;
	}
	is_object = vm_value_is_object(list);
	if (!is_object || vm_object_of(list)->kind != VM_KIND_ARRAY)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &list);
	vm_pin_local(realm->heap, &length);

	/* An array's length is a number of its own; an empty array transfers nothing. */
	status = vm_get(realm, list, vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &length);
	if (status == 0 && vm_value_as_number(length) == 0.0)
		*needs = 0;
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Makes the array of the ports a postMessage call transfers to a window of the sender's own origin, when the message
 * goes as it is.  The ports are kept as they are (usable in both windows); an empty array when there are none.  The list
 * is read in the realm of the script that asked, and the array is made in the home realm (the receiver's: the receiver
 * must not get an object of the sender's realm).
 */
static int
window_message_ports(
	struct vm_realm *realm,
	struct vm_realm *home,
	vm_value list,
	vm_value *ports)
{
	vm_value items[16];
	vm_value item;
	vm_value kind;
	vm_value length_value;
	double length;
	size_t used;
	size_t index;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &item);
	for (slot = 0; slot < 16U; slot++)
		items[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, items, 16U);
	vm_pin_local(realm->heap, &length_value);
	vm_pin_argument(realm->heap, &list);

	/* The items of the list the call gave. */
	used = 0;
	if (vm_value_is_object(list)) {
		status = vm_get(realm, list, vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &length_value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = vm_to_number(realm, length_value, &length);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		for (index = 0; index < (size_t)length && used < 16U; index++) {
			status = vm_get(realm, list, vm_value_int32((int32_t)index), &item);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);

			/* What else the list transfers is no part of the event's ports. */
			status = bind_port_kind(realm, VM_VALUE_UNDEFINED, &item, 1U, &kind);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			if (kind != vm_value_int32(0))
				items[used++] = item;
		}
	}
	status = js_builtin_array(home, used != 0 ? items : NULL, used, ports);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Writes a message into a tape: the value and the transfer list are written by the sender's remote prelude, as a
 * message to a window of another agent is.  A value that cannot be cloned throws, and so does a sender whose prelude
 * cannot run.  Nothing of the receiver is run here.  With kept not NULL (the sender and the receiver are of one origin)
 * the writer may leave the message to go as it is, and *kept says so.
 */
static int
window_message_write(
	struct vm_realm *realm,
	struct bind_window *sender,
	vm_value value,
	vm_value list,
	struct bind_tape *tape,
	int *kept)
{
	struct vm_cell *root;
	vm_value pass[5];
	int list_cell;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	pass[0] = value;
	pass[1] = list;
	pass[2] = VM_VALUE_UNDEFINED;
	pass[3] = VM_VALUE_UNDEFINED;
	pass[4] = VM_VALUE_TRUE;
	vm_pin_local_values(realm->heap, pass, 5U);

	/* The sender's prelude runs before anything of the message is copied. */
	status = bind_remote_ready(sender);
	if (status != 0) {
		if (status != VM_TERMINATED)
			status = bind_throw_dom(realm, "DataCloneError", "Failed to execute 'postMessage' on 'Window': the message could not be cloned.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A list read from the options is kept while it is written. */
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	list_cell = vm_value_is_cell(pass[1]);
	if (list_cell)
		root = vm_value_as_cell(pass[1]);

	/* The writer is the sender's: what it throws is thrown in the realm that handles the call. */
	if (kept != NULL)
		status = bind_remote_write_or_keep(realm, sender, pass, 5U, tape, kept);
	else
		status = bind_remote_write(realm, sender, pass, 2U, tape);
	vm_heap_remove_root(realm->heap, &root);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Queues a message for the callee's Window (postMessage), sent by the window whose script called it (the callee when
 * none did).  Delivery is a later task.
 */
static int
window_post_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *sender;

	UNUSED_PARAMETER(this_value);

	/* The sender is the window whose script called this one (this window when none did): its origin and its global. */
	*result = VM_VALUE_UNDEFINED;
	sender = bind_window_incumbent(realm);
	return bind_window_post(realm, bind_window_of(realm), sender, args, count);
}

/*
 * Queues a message for the target Window, which the sender posts: the event, the timer and the origin are the
 * target's, the options and the ports are read in the realm given (the one whose script asked).  The value and the
 * ports are copied into the target's realm.  Between windows of one origin a primitive that transfers nothing goes as
 * it is, and so does a message that holds what the copy cannot carry.  A message written that cannot be read back
 * arrives as a messageerror event with a null value and no port.
 */
int
bind_window_post(
	struct vm_realm *realm,
	struct bind_window *target,
	struct bind_window *sender,
	const vm_value *args,
	unsigned count)
{
	struct bind_window *window;
	struct bind_event *event;
	struct vm_function *deliver;
	struct vm_string *type;
	struct vm_string *target_origin;
	struct vm_string *origin;
	struct vm_cell *roots[6];
	struct bind_origin wanted;
	struct bind_tape tape;
	vm_value message;
	vm_value message_ports;
	vm_value list;
	vm_value option;
	vm_value event_value;
	vm_value source;
	int present;
	int is_object;
	int option_cell;
	int allowed;
	int copied;
	int may_keep;
	int kept;
	int unreadable;
	int status;
	unsigned registered;
	size_t mark;
	unsigned index;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &event_value);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &message);
	vm_pin_local(realm->heap, &message_ports);
	vm_pin_local(realm->heap, &option);
	vm_pin_local(realm->heap, &source);

	/*
	 * The options value, origin, event, delivery function and copied message survive allocations until the timer owns
	 * them.  The target's window is freed with a managed realm, which the page's code below can cut off from its frame.
	 */
	window = target;
	for (index = 0; index < 6U; index++)
		roots[index] = NULL;
	if (window->realm->managed)
		roots[5] = &window->realm->cell;
	bind_tape_init(&tape);
	registered = 0;
	for (index = 0; index < 6U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The optional target origin is a string, or the field of the options overload. */
	option = js_argument(args, count, 1);
	target_origin = NULL;
	is_object = vm_value_is_object(option);
	if (count >= 2U && option != VM_VALUE_UNDEFINED && is_object) {
		status = bind_get_option(realm, option, "targetOrigin", &present, &option);
		if (status != 0)
			goto cleanup;
		if (!present)
			option = VM_VALUE_UNDEFINED;
	}
	option_cell = vm_value_is_cell(option);
	if (option_cell)
		roots[0] = vm_value_as_cell(option);

	/* The string overload and the options field use the same origin syntax. */
	if (option != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, option, &target_origin);
		if (status != 0)
			goto cleanup;
		roots[0] = &target_origin->cell;
	}

	/* No target origin and '*' allow any window; '/' and a URL allow a window of the origin they name. */
	allowed = target_origin == NULL || vm_string_equal_ascii(target_origin, "*");
	if (!allowed) {
		status = bind_window_post_origin(realm, sender, target_origin, &wanted);
		if (status != 0)
			goto cleanup;
		allowed = bind_origin_same(&wanted, &window->origin);
	}

	/*
	 * The target gets a copy made of its own objects, but for a primitive with nothing to transfer between windows of one
	 * origin.  A value that cannot be cloned throws whatever the target origin is, and the ports and buffers of the
	 * transfer list leave the sender before the origin is judged.  Between windows of one origin a message the copy
	 * cannot carry goes as it is.
	 */
	message = js_argument(args, count, 0);
	message_ports = VM_VALUE_UNDEFINED;
	status = window_message_transfer(realm, args, count, &list);
	if (status != 0)
		goto cleanup;
	copied = !bind_origin_same(&sender->origin, &window->origin) || !bind_origin_same(&bind_window_of(realm)->origin, &window->origin);
	may_keep = 0;
	kept = 0;
	unreadable = 0;
	if (!copied) {
		status = window_message_needs_copy(realm, message, list, &copied);
		if (status != 0)
			goto cleanup;
		may_keep = copied;
	}
	if (copied) {
		status = window_message_write(realm, sender, message, list, &tape, may_keep ? &kept : NULL);
		if (status != 0)
			goto cleanup;

		/* The writer ran the page's code, which may have taken the target away; a sender gone meanwhile still posted. */
		if (window->detached || !allowed) {
			bind_port_drop(sender, &tape);
			goto cleanup;
		}

		/*
		 * A kept message goes on as one that was never copied.  Else the copy is read at once, into the target's realm:
		 * what fails there is not the sender's to hear of.
		 */
		copied = !kept;
		if (copied) {
			status = bind_remote_read(window, &tape, &roots[4], &message, &message_ports);
			if (status != 0)
				goto cleanup;

			/* A window that went while the value was read hears nothing; one still here is told that it could not be read. */
			if (roots[4] == NULL) {
				if (window->detached)
					goto cleanup;
				message = VM_VALUE_NULL;
				message_ports = VM_VALUE_NULL;
				unreadable = 1;
			}
		}
	} else if (!allowed) {
		status = 0;
		goto cleanup;
	}
	origin = vm_string_fixed_utf8(realm->heap, window->origin.text, strlen(window->origin.text));
	if (origin == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[1] = &origin->cell;

	/* The message event carries the value in this realm and names this page as its source; a messageerror carries no value. */
	type = vm_atom_from_ascii(realm->heap, unreadable ? "messageerror" : "message");
	if (type == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The new event carries this realm's message type. */
	status = bind_event_create(window, BIND_MESSAGE_EVENT, type, &event_value, &event);
	if (status != 0)
		goto cleanup;
	roots[2] = vm_value_as_cell(event_value);
	event->detail = message;
	vm_heap_barrier_value(realm->heap, &event->cell, event->detail);

	/* The event names the sender's origin and its global. */
	event->origin = origin;
	if (sender != window) {
		event->origin = vm_string_fixed_utf8(realm->heap, sender->origin.text, strlen(sender->origin.text));
		if (event->origin == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	}
	vm_heap_barrier(realm->heap, &event->cell, event->origin);
	/* The view comes back in a local: the call may run a script, so the store and its barrier follow it. */
	status = bind_window_view(realm, window, sender, &source);
	event->source = source;
	vm_heap_barrier_value(realm->heap, &event->cell, source);
	if (status != 0)
		goto cleanup;
	event->trusted = 1;

	/* The ports transferred with the message (the second argument's transfer list, or the options' transfer). */
	if (!copied) {
		status = window_message_ports(realm, window->realm, list, &message_ports);
		if (status != 0)
			goto cleanup;
	}
	vm_write(realm->heap, &event->cell, &event->ports, message_ports);

	/* A zero-delay timer supplies the task boundary and keeps the event alive. */
	deliver = vm_function_create_native(window->realm, "deliver message", 0, window_deliver_message);
	if (deliver == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Hold the callback until the timer retains it. */
	roots[3] = &deliver->object.cell;
	deliver->data = event_value;
	vm_heap_barrier_value(realm->heap, &deliver->object.cell, event_value);
	status = bind_timer_start(window->realm, vm_value_cell(deliver), 0.0, 0U);

cleanup:
	/* Release exactly the temporary roots registered by this call, and the copy's tape. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	bind_tape_release(&tape);

	/* Return any error after releasing every temporary root. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the message is waiting in the task queue (or was dropped). */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Gives the origin a postMessage target origin other than '*' names: the
 * sender's for '/', a URL's for any other.  Throws a SyntaxError when the
 * text is not a URL or names an opaque origin.
 */
int
bind_window_post_origin(
	struct vm_realm *realm,
	const struct bind_window *sender,
	const struct vm_string *target_origin,
	struct bind_origin *origin)
{
	struct wb_buffer text;
	struct wb_buffer message;
	struct net_url url;
	int error;

	/* '/' is the sender's own origin, an opaque one too. */
	if (vm_string_equal_ascii(target_origin, "/")) {
		*origin = sender->origin;
		return 0;
	}

	/* Any other text is a URL, whose origin it names. */
	wb_buffer_init(&text);
	memset(&url, 0, sizeof(url));
	error = vm_string_to_utf8(target_origin, &text);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, NULL, &url);
	if (error == 0)
		error = bind_origin_of_url(&url, origin);

	/* A socket's or an ftp server's URL has an origin too, which no document is of. */
	if (error == 0 && url.scheme != NULL && (strcmp(url.scheme, "ws") == 0 || strcmp(url.scheme, "wss") == 0 || strcmp(url.scheme, "ftp") == 0)) {
		memset(origin, 0, sizeof(*origin));
		origin->kind = BIND_ORIGIN_TUPLE;
		snprintf(origin->text, sizeof(origin->text), "%s://", url.scheme);
	}
	net_url_release(&url);

	/* No URL ("null" among them), or one whose origin no window can be the same as. */
	if (error == EINVAL || (error == 0 && origin->kind == BIND_ORIGIN_OPAQUE)) {
		wb_buffer_init(&message);
		error = wb_buffer_append_string(&message, "Failed to execute 'postMessage' on 'Window': Invalid target origin '");
		if (error == 0)
			error = wb_buffer_append(&message, text.data, text.length);
		if (error == 0)
			error = wb_buffer_append_string(&message, "' in a call to 'postMessage'.");
		if (error == 0)
			error = bind_throw_dom(realm, "SyntaxError", wb_buffer_string(&message));
		wb_buffer_release(&message);
	}
	wb_buffer_release(&text);
	return error;
}

/* Dispatches the MessageEvent kept by a postMessage task. */
static int
window_deliver_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct bind_window *window;
	vm_value event_value;
	int canceled;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The timer callback's private value is the event made by postMessage; nothing here uses a cell after its dispatch. */
	*result = VM_VALUE_UNDEFINED;
	cover = vm_cover_native(realm, window_deliver_message);
	window = bind_window_of(realm);
	event_value = js_builtin_callee(realm)->data;
	status = bind_dispatch_covered(cover, window, vm_value_cell(realm->global), event_value, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: every listener has seen the message. */
	return 0;
}

/* Reports the viewport's width (innerWidth). */
static int
window_inner_width(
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

	/* The size the page gave the window. */
	window = bind_window_of(realm);
	status = bind_frame_viewport(window);
	if (status != 0)
		return status;
	*result = vm_value_int32(window->viewport_width);

	/* Succeeded: the width is reported. */
	return 0;
}

/* Reports the viewport's height (innerHeight). */
static int
window_inner_height(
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

	/* The size the page gave the window. */
	window = bind_window_of(realm);
	status = bind_frame_viewport(window);
	if (status != 0)
		return status;
	*result = vm_value_int32(window->viewport_height);

	/* Succeeded: the height is reported. */
	return 0;
}

/* Reports an exception a microtask threw (the checkpoint's report). */
static void
window_report_job(
	struct vm_realm *realm,
	vm_value exception,
	void *context)
{
	struct bind_window *window;

	/* To the console of the window of the realm it was thrown in (a frame's own), as uncaught. */
	window = context;
	if (realm->host != NULL)
		window = realm->host;
	bind_report_exception(window, exception);
}

/*
 * Hears, at the end of a checkpoint, that the realm has rejections for the
 * window, and queues the task that tells the page of them, ahead of the
 * timers queued before it.  No script runs here.
 */
static void
window_rejections_ready(
	struct vm_realm *realm)
{
	struct bind_window *window;
	struct bind_window *queue;
	struct vm_function *function;
	struct vm_rejection record;
	vm_value reason;
	void *runner;
	size_t mark;
	int status;

	/* A window that is gone hears nothing. */
	window = realm->host;
	if (window == NULL || window->detached) {
		wb_vector_clear(&realm->notices);
		return;
	}

	/* One task takes all that waits when it runs. */
	if (window->rejection_task)
		return;

	/*
	 * On the page's thread it waits on the timers of the page's own window, so that the tasks of the windows run in the
	 * order they were asked for, whichever threads their frames have (a round of timers runs the frames' timers first).  A
	 * frame's thread keeps it on the frame's own timers, which that thread looks at.
	 */
	queue = window;
	runner = bind_thread_runner();
	if (runner == NULL)
		queue = window_top(window);

	/* The task, a function of the browser's own on the timers, which runs in the window's realm. */
	status = js_builtin_function(realm, "", 0, window_notify_rejections, NULL, &function);
	if (status == 0)
		status = bind_timer_start(queue->realm, vm_value_cell(function), 0.0, BIND_TIMER_OWN | BIND_TIMER_FRONT);
	if (status == 0) {
		window->rejection_task = 1;
		return;
	}

	/* Without memory for it, the unhandled ones are only written to the console. */
	record.promise = VM_VALUE_UNDEFINED;
	record.source = VM_VALUE_UNDEFINED;
	reason = VM_VALUE_UNDEFINED;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &record.promise);
	vm_pin_local(realm->heap, &record.source);
	vm_pin_local(realm->heap, &reason);
	while (realm->notices.count != 0 && !window->detached) {
		window_take_notice(realm, &record);
		if (record.kind == VM_REJECTION_UNHANDLED) {
			(void)vm_promise_state(record.promise, &reason);
			window_rejection_console(window, reason, &record);
		}
	}
	vm_pin_leave(realm->heap, mark);
}

/*
 * The task that tells a window's page of the rejections waiting: of each
 * promise still unhandled unhandledrejection is fired (and, unless it is
 * canceled, its line written to the console), of each handled one that was
 * told of rejectionhandled.  Those that come while it runs wait for the next
 * one.
 */
static int
window_notify_rejections(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_rejection record;
	size_t left;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window that let its record go has nothing to tell. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	window->rejection_task = 0;

	/* Keeps in slots what is read after a call that may collect. */
	record.promise = VM_VALUE_UNDEFINED;
	record.source = VM_VALUE_UNDEFINED;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &record.promise);
	vm_pin_local(realm->heap, &record.source);

	/* Each of those waiting now, in order, while the window lives. */
	status = 0;
	for (left = realm->notices.count; left != 0 && realm->notices.count != 0 && status == 0; left--) {
		if (window->detached)
			break;
		window_take_notice(realm, &record);
		if (record.kind == VM_REJECTION_UNHANDLED) {
			status = window_notify_unhandled(window, &record);
		} else {
			status = window_notify_handled(window, &record);
		}
	}

	/* The rest of a window that is gone is forgotten. */
	if (window->detached)
		wb_vector_clear(&realm->notices);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the page heard of them. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Takes the first record off a realm's notices; the caller keeps what it holds alive. */
static void
window_take_notice(
	struct vm_realm *realm,
	struct vm_rejection *record)
{
	struct vm_rejection *first;

	/* A copy, and the rest moved down a place. */
	first = wb_vector_at(&realm->notices, 0);
	*record = *first;
	memmove(first, first + 1, (realm->notices.count - 1U) * sizeof(*first));
	wb_vector_pop(&realm->notices);
}

/* Tells a window's page of one rejection that is still unhandled. */
static int
window_notify_unhandled(
	struct bind_window *window,
	const struct vm_rejection *record)
{
	struct vm_heap *heap;
	vm_value reason;
	int handled;
	int canceled;
	size_t mark;
	int status;

	/* One a handler came to meanwhile is not told of. */
	handled = vm_promise_handled(record->promise);
	if (handled)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &reason);
	(void)vm_promise_state(record->promise, &reason);

	/* The event; a rejection from a script whose errors are muted gives the page none. */
	canceled = 0;
	if (record->muted == 0U) {
		status = window_rejection_fire(window, "unhandledrejection", 1, record->promise, reason, &canceled);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* The console's line, unless the page took it. */
	if (!canceled && !window->detached)
		window_rejection_console(window, reason, record);

	/* A handler that comes later is told of too. */
	if (record->muted == 0U) {
		handled = vm_promise_handled(record->promise);
		if (!handled)
			vm_promise_reported(record->promise, window->rejection_number);
	}

	/* Succeeded: the page heard of it. */
	return vm_pin_return(heap, mark, 0);
}

/* Tells of a handler that came to a promise a window had told of as unhandled: rejectionhandled, at that window. */
static int
window_notify_handled(
	struct bind_window *window,
	const struct vm_rejection *record)
{
	struct bind_window *target;
	struct vm_heap *heap;
	vm_value reason;
	int canceled;
	size_t mark;
	int status;

	/* A window that is gone hears nothing. */
	target = window_rejection_target(window, record->window);
	if (target == NULL || target->detached)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &reason);
	(void)vm_promise_state(record->promise, &reason);

	/* The event, which nothing cancels. */
	canceled = 0;
	status = window_rejection_fire(target, "rejectionhandled", 0, record->promise, reason, &canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the window heard of it. */
	return vm_pin_return(heap, mark, 0);
}

/* Finds the window of a number among the window's page's (its own and those of its host's list, in its heap), or NULL. */
static struct bind_window *
window_rejection_target(
	struct bind_window *window,
	uint32_t number)
{
	struct bind_window *other;

	/* The window itself, which a worker's is alone. */
	if (window->rejection_number == number)
		return window;
	if (window->host.windows == NULL)
		return NULL;

	/* Those of the page, the frames' among them. */
	for (other = *window->host.windows; other != NULL; other = other->list_next) {
		if (other->rejection_number == number && other->realm->heap == window->realm->heap)
			return other;
	}

	/* It is gone. */
	return NULL;
}

/* Fires a trusted PromiseRejectionEvent at a window; *canceled says whether a listener canceled it. */
static int
window_rejection_fire(
	struct bind_window *window,
	const char *type,
	int cancelable,
	vm_value promise,
	vm_value reason,
	int *canceled)
{
	struct bind_event *event;
	struct vm_realm *realm;
	vm_value event_value;
	vm_value kept_realm;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect; a listener may take the frame out. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &event_value);
	vm_pin_local(realm->heap, &kept_realm);
	if (realm->managed)
		vm_keep(&kept_realm, realm);

	/* The event, at the window. */
	status = bind_surface_rejection_event(window, type, cancelable, promise, reason, &event_value, &event);
	if (status == 0)
		status = bind_dispatch(window, vm_value_cell(realm->global), event_value, canceled);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the listeners have run. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Writes the console's line of an unhandled rejection, from the place its reason was thrown at. */
static void
window_rejection_console(
	struct bind_window *window,
	vm_value reason,
	const struct vm_rejection *record)
{
	struct vm_realm *realm;
	vm_value saved_throw;
	vm_value saved_source;
	uint32_t saved_line;
	uint32_t saved_column;
	char saved_stack[sizeof(realm->throw_stack)];
	size_t mark;

	/* The realm's place of a throw is kept while the record's takes it. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &saved_throw);
	vm_pin_local(realm->heap, &saved_source);
	saved_throw = realm->throw_value;
	saved_source = realm->throw_source;
	saved_line = realm->throw_line;
	saved_column = realm->throw_column;
	memcpy(saved_stack, realm->throw_stack, sizeof(saved_stack));
	realm->throw_value = reason;
	realm->throw_source = record->source;
	realm->throw_line = record->line;
	realm->throw_column = record->column;
	realm->throw_stack[0] = '\0';

	/* Reported as a promise's, which gives the page no error event. */
	realm->reporting_rejection = 1;
	window_report_exception(window, reason);
	realm->reporting_rejection = 0;

	/* What it was before. */
	realm->throw_value = saved_throw;
	realm->throw_source = saved_source;
	realm->throw_line = saved_line;
	realm->throw_column = saved_column;
	memcpy(realm->throw_stack, saved_stack, sizeof(saved_stack));
	vm_pin_leave(realm->heap, mark);
}

/* Says that a microtask ended with an error that is not an exception (the checkpoint's failure report). */
static void
window_report_job_failure(
	struct vm_realm *realm,
	int status,
	void *context)
{
	struct bind_window *window;

	/* Through the window of the realm it ran in (a frame's own). */
	window = context;
	if (realm->host != NULL)
		window = realm->host;
	window_report_stop(window, status);
}

/* Releases host C state without reading any potentially finalized DOM cells. */
static void
window_release(
	void *context)
{
	struct bind_window *window;
	size_t index;

	/* Removes registrations while the C realm and heap tables still exist. */
	window = context;
	window_unlist(window);
	html_parser_destroy(window->document_parser);
	bind_environment_release(window);
	bind_surface_release(window);
	bind_webgpu_release(window);
	bind_highlights_release(window);
	bind_style_context_release(window);
	bind_style_memo_release(window);
	for (index = 0; index < window->registered_sheets.count; index++)
		css_sheet_destroy(*(struct css_sheet **)wb_vector_at(&window->registered_sheets, index));
	wb_vector_release(&window->registered_sheets);
	dom_removal_unsubscribe(window->fullscreen_removal);
	wb_vector_release(&window->fullscreen_elements);
	if (window->realm->host == window)
		window->realm->host = NULL;
	window->realm->rejections_ready = NULL;
	window->realm->host_trace = NULL;
	window->realm->host_release = NULL;
	vm_heap_remove_tracer(window->realm->heap, window_trace, window);

	/* Timer storage contains values, but releasing it reads none of them. */
	wb_vector_release(&window->timers);
	free(window->timer_buckets);
	wb_vector_release(&window->tasks);
	wb_vector_release(&window->port_carried);
	for (index = 0; index < window->bytes_carried.count; index++)
		free(((struct bind_tape_item *)wb_vector_at(&window->bytes_carried, index))->bytes);
	wb_vector_release(&window->bytes_carried);
	wb_buffer_release(&window->embedder_origins);
	wb_buffer_release(&window->ancestor_list);
	bind_csp_release(window);
	free(window->declared_policy);
	bind_window_release_text_target(window);
	free(window->worker_url);
	webaudio_seat_release(window->seat);
	bind_web_audio_window_release(window);
	free(window->top_navigation);
	free(window->top_navigation_post);
	free(window->top_navigation_referrer);
	free(window->top_navigation_rules);
	free(window->form_rules);
	free(window->form_rules_url);
	free(window->form_post);
	free(window->form_post_url);
	bind_object_url_kept_release(window);
	if (window->open_request != NULL) {
		bind_open_request_release(window->open_request);
		free(window->open_request);
	}
	free(window);

	/* Succeeded: the owner may now release its VM stack. */
	return;
}

/* Marks the cells the window holds: the prototypes, the console, its listeners, the timers and the scheduled tasks. */
static void
window_trace(
	struct vm_heap *heap,
	void *context)
{
	struct bind_window *window;
	size_t held;
	int index;

	/* The owned Document remains available even if global.document was removed. */
	window = context;
	vm_heap_mark(heap, &window->document->node.cell);
	html_parser_trace_owned(heap, window->document_parser);
	bind_environment_trace(heap, window);
	bind_surface_trace(heap, window);
	bind_subtle_trace(heap, window);
	bind_webgpu_trace(heap, window);

	/* Initial blank fallback metadata belongs to this managed owner. */
	VM_HEAP_VISIT_FIELD(heap, window->base_url);
	VM_HEAP_VISIT_FIELD(heap, window->target_name);
	VM_HEAP_VISIT_FIELD(heap, window->computed_pseudo_name);
	VM_HEAP_VISIT_FIELD(heap, window->status_text);
	VM_HEAP_VISIT_FIELD(heap, window->style_media);
	for (index = 0; index < BIND_BAR_PROPS; index++)
		VM_HEAP_VISIT_FIELD(heap, window->bar_props[index]);
	VM_HEAP_VISIT_FIELD(heap, window->external);
	vm_heap_visit(heap, &window->current_event);

	/* Saved child Windows retain their ancestors and their connected frame. */
	if (window->parent_global != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->parent_global);
	if (window->top_global != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->top_global);
	if (window->frame != NULL)
		vm_heap_mark(heap, &window->frame->node.cell);

	/* The interfaces keep every saved wrapper's native methods alive. */
	for (index = 0; index < BIND_INTERFACES; index++) {
		VM_HEAP_VISIT_FIELD(heap, window->prototypes[index]);
	}

	/* The accessor the window's thrown exceptions share. */
	VM_HEAP_VISIT_FIELD(heap, window->stack_accessor);

	/* The console, the location, the hyperlink follower, the listeners and the timers. */
	VM_HEAP_VISIT_FIELD(heap, window->console);
	VM_HEAP_VISIT_FIELD(heap, window->location);
	VM_HEAP_VISIT_FIELD(heap, window->ancestor_strings);
	vm_heap_visit(heap, &window->follow_hyperlink);
	vm_heap_visit(heap, &window->submit_form);
	vm_heap_visit(heap, &window->validate_form);
	vm_heap_visit(heap, &window->navigation_handoff);
	vm_heap_visit(heap, &window->violation_hook);
	vm_heap_visit(heap, &window->trusted_default);
	vm_heap_visit(heap, &window->refresh_hook);
	vm_heap_visit(heap, &window->storage_hook);
	vm_heap_visit(heap, &window->nonce_reader);
	vm_heap_visit(heap, &window->prelude_registry);
	vm_heap_visit(heap, &window->animation_hook);
	vm_heap_visit(heap, &window->timeline_hook);
	vm_heap_visit(heap, &window->transition_hook);
	vm_heap_visit(heap, &window->media_hook);
	vm_heap_visit(heap, &window->video_frame_hook);
	vm_heap_visit(heap, &window->rendering_end);
	vm_heap_visit(heap, &window->canvas_noted);
	vm_heap_visit(heap, &window->canvas_hook);
	vm_heap_visit(heap, &window->object_url_reader);
	vm_heap_visit(heap, &window->media_query_hook);
	vm_heap_visit(heap, &window->cookie_hook);
	vm_heap_visit(heap, &window->svg_string_hook);
	vm_heap_visit(heap, &window->viewport_hook);
	vm_heap_visit(heap, &window->fullscreen_hook);
	vm_heap_visit(heap, &window->fullscreen_asker);
	vm_heap_visit(heap, &window->fullscreen_leaver);
	vm_heap_visit(heap, &window->close_hook);
	vm_heap_visit(heap, &window->css_register_property);
	vm_heap_visit(heap, &window->css_highlights);
	vm_heap_visit(heap, &window->css_animated_value);
	vm_heap_visit(heap, &window->css_animated_keys);
	for (held = 0; held < window->fullscreen_elements.count; held++)
		vm_heap_visit(heap, (struct vm_cell **)wb_vector_at(&window->fullscreen_elements, held));
	vm_heap_visit(heap, &window->clipboard_hook);
	vm_heap_visit(heap, &window->selection_range);
	vm_heap_visit(heap, &window->editing_hook);
	vm_heap_visit(heap, &window->composition_range);
	vm_heap_visit(heap, &window->selection_hook);
	vm_heap_visit(heap, &window->highlight_hook);
	bind_highlights_trace(heap, window);
	bind_text_target_trace(heap, window);
	vm_heap_visit(heap, &window->window_wrapper);
	vm_heap_visit(heap, &window->frame_proxy_maker);
	vm_heap_visit(heap, &window->attribute_navigator);
	vm_heap_visit(heap, &window->joint_hook);
	vm_heap_visit(heap, &window->page_hook);
	vm_heap_visit(heap, &window->event_is_trusted);
	bind_remote_trace(heap, window);
	vm_heap_visit(heap, &window->listeners);
	bind_timers_trace(heap, window);
	bind_scheduler_trace(heap, window);

	/* The lists kept for the named properties. */
	VM_HEAP_VISIT_FIELD(heap, window->named_lists);
	VM_HEAP_VISIT_FIELD(heap, window->document_lists);

	/* The storage objects made so far. */
	VM_HEAP_VISIT_FIELD(heap, window->local_storage);
	if (window->session_storage != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->session_storage);
}

/*
 * Makes a new opaque origin: the same as nothing but its copies.
 */
void
bind_origin_opaque(
	struct bind_origin *origin)
{
	static uint64_t next;

	/* A number no other opaque origin of the process has. */
	memset(origin, 0, sizeof(*origin));
	origin->kind = BIND_ORIGIN_OPAQUE;
	origin->id = portable_atomic_add_fetch(&next, 1, PORTABLE_RELAXED);
	snprintf(origin->text, sizeof(origin->text), "null");
}

/*
 * Makes the origin of a document made from a URL: a web URL's tuple, the
 * profile local files share, the creator's tuple for a blob: URL, and an
 * opaque origin for any other (a data: or about: URL).  Returns 0.
 */
int
bind_origin_of_url(
	const struct net_url *url,
	struct bind_origin *origin)
{
	struct wb_buffer text;
	int error;

	/* A local file is of the profile every local file shares. */
	if (url->scheme != NULL && strcmp(url->scheme, "file") == 0) {
		memset(origin, 0, sizeof(*origin));
		origin->kind = BIND_ORIGIN_FILE;
		snprintf(origin->text, sizeof(origin->text), "null");
		return 0;
	}

	/* A web URL's origin, and a blob: URL's of one. */
	if (url->scheme != NULL && (net_http_is_web(url->scheme) || strcmp(url->scheme, "blob") == 0)) {
		wb_buffer_init(&text);
		error = net_url_component(url, NET_URL_ORIGIN, &text);
		if (error == 0 && strstr(wb_buffer_string(&text), "://") != NULL && text.length < sizeof(origin->text)) {
			memset(origin, 0, sizeof(*origin));
			origin->kind = BIND_ORIGIN_TUPLE;
			memcpy(origin->text, text.data, text.length);
			origin->text[text.length] = '\0';
			wb_buffer_release(&text);
			return 0;
		}
		wb_buffer_release(&text);
	}

	/* Any other URL's document has an origin of its own. */
	bind_origin_opaque(origin);
	return 0;
}

/*
 * Tells whether two origins are the same.
 */
int
bind_origin_same(
	const struct bind_origin *a,
	const struct bind_origin *b)
{
	if (a->kind != b->kind)
		return 0;
	if (a->kind == BIND_ORIGIN_TUPLE)
		return strcmp(a->text, b->text) == 0;
	if (a->kind == BIND_ORIGIN_FILE)
		return 1;
	return a->id != 0 && a->id == b->id;
}

/*
 * Tells whether a URL is of an origin's own: a data: or blob: URL always;
 * a local file (an absolute path, or a file: URL) when the origin is the
 * file profile; a web URL when it has the origin's tuple.
 */
int
bind_origin_owns_url(
	const struct bind_origin *origin,
	const char *url)
{
	struct wb_buffer text;
	struct net_url parsed;
	int own;
	int error;

	if (strncmp(url, "data:", 5U) == 0 || strncmp(url, "blob:", 5U) == 0)
		return 1;

	/* A local file's path. */
	if (wb_os_path_is_absolute(url))
		return origin->kind == BIND_ORIGIN_FILE;

	/* Any other URL, by its scheme. */
	memset(&parsed, 0, sizeof(parsed));
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error != 0)
		return 0;
	own = 0;
	if (parsed.scheme != NULL && strcmp(parsed.scheme, "file") == 0) {
		own = origin->kind == BIND_ORIGIN_FILE;
	} else if (parsed.scheme != NULL && net_http_is_web(parsed.scheme) && origin->kind == BIND_ORIGIN_TUPLE) {
		wb_buffer_init(&text);
		error = net_url_component(&parsed, NET_URL_ORIGIN, &text);
		own = error == 0 && strcmp(wb_buffer_string(&text), origin->text) == 0;
		wb_buffer_release(&text);
	}
	net_url_release(&parsed);
	return own;
}

/*
 * Tells whether a response is of an origin's own: the URL it ended at after
 * its redirects is the origin's, and no redirect on the way changed origin
 * (origin_changes, net_response's count).  The response of a request that
 * once left for another origin is another origin's, even when it came back.
 */
int
bind_origin_owns_response(
	const struct bind_origin *origin,
	const char *url,
	int origin_changes)
{
	int own;

	/* A request that went by way of another origin stays another's. */
	if (origin_changes != 0)
		return 0;

	/* Its own when the URL it ended at is. */
	own = bind_origin_owns_url(origin, url);
	return own;
}

/*
 * The origin of a window's document.
 */
const struct bind_origin *
bind_window_origin(
	const struct bind_window *window)
{
	return &window->origin;
}

/*
 * Gives a window's document its origin.
 */
void
bind_window_set_origin(
	struct bind_window *window,
	const struct bind_origin *origin)
{
	window->origin = *origin;
	window->opaque = origin->kind == BIND_ORIGIN_OPAQUE;
}
