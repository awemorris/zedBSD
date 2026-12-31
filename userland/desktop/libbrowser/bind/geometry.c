/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The geometry of elements for scripts (ws074-p031): getBoundingClientRect
 * and getClientRects with DOMRect, the client, offset and scroll sizes,
 * and the window's scroll position.  getClientRects returns a DOMRectList,
 * a fixed list whose rectangles a script reads but cannot replace.
 *
 * The host says where a node is on the page as it is laid out now (it
 * lays the page out first when the document changed, as other browsers
 * do when a script asks), in CSS pixels from the document's top left; the
 * rectangles a script gets are the viewport's, the document's scroll taken
 * off.  The root element's client size is the viewport's and its scroll
 * size the document's; any other element's scroll size is its client size
 * (the layout does not keep how far a box's content overflows it), and
 * its scroll position is 0 (boxes do not scroll).  A node without a box
 * has an empty rectangle and sizes of 0.
 *
 * ws074-p082 adds offsetParent, offsetTop and offsetLeft (CSSOM View: the
 * nearest positioned ancestor, table cell or table, or the body), and the
 * scroll a script asks for: window.scrollTo, scroll and scrollBy, an
 * element's scrollIntoView, and the root element's scrollTo, scroll,
 * scrollBy and scrollTop, which move the document (the host keeps the
 * scroll inside it; boxes do not scroll, and the page not sideways).
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "css/css.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long the user's scrolls stop before the scrollend event follows (milliseconds). */
#define GEOMETRY_SCROLL_SETTLE_MS 100.0
/* A scroller that snaps waits longer before it comes to rest, so that a short pause of a finger on a pad does not pull it. */
#define GEOMETRY_SNAP_SETTLE_MS 200.0

/* How many parts a rectangle has: the members of geometry_rect_members, without its end. */
#define GEOMETRY_RECT_PARTS	8U

/* The most rectangles one getClientRects lists. */
#define GEOMETRY_RECTS_MAX	1048576U

/*
 * The measures of an element the getters report (the part a getter asks
 * geometry_measure for).
 */
enum geometry_part {
	GEOMETRY_CLIENT_WIDTH,
	GEOMETRY_CLIENT_HEIGHT,
	GEOMETRY_CLIENT_TOP,
	GEOMETRY_CLIENT_LEFT,
	GEOMETRY_SCROLL_WIDTH,
	GEOMETRY_SCROLL_HEIGHT,
	GEOMETRY_SCROLL_TOP,
	GEOMETRY_SCROLL_LEFT,
	GEOMETRY_OFFSET_WIDTH,
	GEOMETRY_OFFSET_HEIGHT
};

/*
 * The parts of a DOMRect its getters report (the part is the getter
 * function's data).
 */
enum geometry_rect_part {
	GEOMETRY_RECT_X,
	GEOMETRY_RECT_Y,
	GEOMETRY_RECT_WIDTH,
	GEOMETRY_RECT_HEIGHT,
	GEOMETRY_RECT_TOP,
	GEOMETRY_RECT_RIGHT,
	GEOMETRY_RECT_BOTTOM,
	GEOMETRY_RECT_LEFT
};

/*
 * The state of a DOMRect or DOMRectReadOnly, the cell its object wraps:
 * its place and size in CSS pixels, and whether it is a DOMRect (whose
 * place and size a script may set).  The width and height may be negative
 * when a script makes the rectangle so; top, right, bottom and left are the
 * edges either way.
 */
struct geometry_rect {
	struct vm_cell cell;
	double x;
	double y;
	double width;
	double height;
	int is_mutable;
};

/* What an element stands for of the document's view (geometry_view), as bits. */
enum {
	GEOMETRY_VIEW_CLIENT = 1,
	GEOMETRY_VIEW_SCROLL = 2,
	GEOMETRY_VIEW_STILL = 4
};

/* The behavior a scroll names: none ("auto" too) takes its scroller's scroll-behavior. */
enum {
	SCROLL_AUTO,
	SCROLL_SMOOTH,
	SCROLL_INSTANT
};

/*
 * One member of a rectangle: its name, the part its getter reports, and
 * whether DOMRect has its own attribute of it that can be set.
 */
struct geometry_rect_member {
	const char *name;
	int part;
	int writable;
};

/* A caret to bring into view in place of an element: the boundary point it is at, or from it to another (end not NULL). */
struct geometry_caret {
	struct dom_node *node;
	uint32_t offset;
	struct dom_node *end;
	uint32_t end_offset;
};

static int geometry_measure(struct vm_realm *realm, vm_value this_value, int part, vm_value *result);
static int geometry_element_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int geometry_box(struct bind_window *window, struct dom_element *element, struct bind_box *box);
static int geometry_style_of(struct bind_window *window, struct dom_element *element, struct css_style *style);
static int geometry_scroll_box(struct bind_window *window, struct dom_element *element, struct bind_box *box);
static int geometry_box_with(struct bind_window *window, struct dom_element *element, struct bind_box *box, int scroll);
static int geometry_line_rects(struct bind_window *window, struct dom_element *element, struct bind_rect *local, size_t room, struct bind_rect **parts, size_t *lines);
static void geometry_rects_union(const struct bind_rect *parts, size_t lines, struct bind_rect *rect);
static int geometry_target(struct bind_window *window, struct dom_element *anchor, const struct geometry_caret *caret, const double *part, struct bind_box *box);
static void geometry_painted(struct bind_box *box);
static void geometry_span(struct bind_window *window, const struct geometry_caret *caret, int painted, struct bind_rect *rect);
static int geometry_reveal(struct bind_window *window, struct dom_element *element, const struct geometry_caret *caret, int block_align, int inline_align, int behavior, int stay);
static void geometry_reveal_place(struct bind_window *window, struct dom_node *node, uint32_t offset, int align);
static void geometry_snap_area(struct bind_box *box);
static void geometry_port(double *s0, double *s1, double near_pad, double far_pad);
static int geometry_reveal_document(struct bind_window *window, const struct bind_box *box, int block_align, int inline_align, int behavior);
static int geometry_element_scroll(struct bind_window *window, struct dom_element *element, double x, int given_x, double y, int given_y, int relative, int behavior, double *ahead);
static double geometry_element_zoom(struct bind_window *window, struct dom_element *element);
static int geometry_is_root(const struct bind_window *window, const struct dom_element *element);
static int geometry_view(struct bind_window *window, struct dom_element *element);
static int geometry_scrolls_itself(struct bind_window *window, struct dom_element *element);
static void geometry_scroll_current(struct bind_window *window, double *x, double *y);
static void geometry_scroll(const struct bind_window *window, double *x, double *y);
static double geometry_round(double value);
static int geometry_measure_zoomed(int part, int root);
static int geometry_position(struct bind_window *window, struct dom_element *element, int *position, int *declared, int *contents);
static int geometry_offset_parent(struct bind_window *window, struct dom_element *element, struct dom_element **parent);
static int geometry_fixed_container(struct bind_window *window, struct dom_element *element, int *contains);
static int geometry_zoom_differs(struct bind_window *window, struct dom_element *ancestor, double zoom);
static int geometry_offset(struct vm_realm *realm, vm_value this_value, int top, vm_value *result);
static int geometry_scroll_behavior(struct vm_realm *realm, vm_value options, int *behavior);
static int geometry_scroll_arguments(struct vm_realm *realm, const vm_value *args, unsigned count, double *x, double *y, int *given_x, int *given_y, int *behavior);
static int geometry_scroll_move(struct bind_window *window, double x, double y, unsigned axes, int relative, int behavior);
static double geometry_finite(double value);
static int geometry_stops_offset(const struct dom_node *node);
static int geometry_rect_create(struct bind_window *window, double x, double y, double width, double height, vm_value *value);
static int geometry_rect_make(struct bind_window *window, struct vm_object *prototype, const double *numbers, int is_mutable, vm_value *value);
static int geometry_rect_new(struct vm_realm *realm, struct vm_object *fallback, const vm_value *args, unsigned count, int is_mutable, vm_value *result);
static int geometry_rect_init(struct vm_realm *realm, vm_value init, const char *type_error, double *numbers);
static int geometry_rect_from_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static double geometry_nan_min(double left, double right);
static double geometry_nan_max(double left, double right);
static int geometry_rect_of(struct vm_realm *realm, vm_value value, struct geometry_rect **rect);
static int geometry_rect_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_rect_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_rect_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static double geometry_rect_value(const struct geometry_rect *rect, int part);

/* The state of a DOMRect, which refers to nothing. */
static const struct vm_cell_type geometry_rect_type = { "dom-rect", NULL, NULL, VM_CELL_FIXED | VM_CELL_LEAF };

/*
 * The members of a rectangle, in the order toJSON writes them: DOMRect has
 * its own x, y, width and height, and DOMRectReadOnly, which it inherits
 * from, has all eight.  The table is constant for the life of the program.
 */
static const struct geometry_rect_member geometry_rect_members[] = {
	{ "x", GEOMETRY_RECT_X, 1 },
	{ "y", GEOMETRY_RECT_Y, 1 },
	{ "width", GEOMETRY_RECT_WIDTH, 1 },
	{ "height", GEOMETRY_RECT_HEIGHT, 1 },
	{ "top", GEOMETRY_RECT_TOP, 0 },
	{ "right", GEOMETRY_RECT_RIGHT, 0 },
	{ "bottom", GEOMETRY_RECT_BOTTOM, 0 },
	{ "left", GEOMETRY_RECT_LEFT, 0 },
	{ NULL, 0, 0 }
};

/*
 * The DOMRect interface.  Its attributes are installed from
 * geometry_rect_members by bind_geometry_install, and it inherits from
 * DOMRectReadOnly, which bind_geometry_inherit makes it do.
 */
const struct bind_interface bind_dom_rect_interface = {
	"DOMRect", BIND_NO_PARENT, 0, geometry_rect_construct, NULL, NULL, NULL
};

static int geometry_rect_list_of(struct vm_realm *realm, vm_value this_value, struct vm_object **list);
static int geometry_rect_list_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_rect_list_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct vm_object *geometry_rect_list_begin(struct vm_realm *realm);
static void geometry_rect_list_end(struct vm_object *list, uint32_t count, vm_value *result);
static int geometry_rect_list_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int geometry_rect_list_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int geometry_rect_list_prevent_extensions(struct vm_object *object, int *allowed);

/*
 * The policy of a DOMRectList: its rectangles are entries that are not
 * writable, made before the policy is set, which then refuses to define
 * or delete an index and to seal the list.
 */
static const struct vm_native_operations geometry_rect_list_native = {
	NULL,
	NULL,
	geometry_rect_list_define,
	geometry_rect_list_delete,
	geometry_rect_list_prevent_extensions, NULL, NULL
};

/*
 * The attributes of DOMRectList.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute geometry_rect_list_attributes[] = {
	{ "length", geometry_rect_list_length, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of DOMRectList.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation geometry_rect_list_operations[] = {
	{ "item", 1, geometry_rect_list_item },
	{ NULL, 0, NULL }
};

/*
 * The DOMRectList interface (getClientRects): a fixed list of DOMRects,
 * which keeps its number in its object's reserved field.
 */
const struct bind_interface bind_dom_rect_list_interface = {
	"DOMRectList", BIND_NO_PARENT, 0, NULL, geometry_rect_list_attributes, geometry_rect_list_operations, NULL
};

/*
 * Adds DOMRect's attributes to its prototype: an accessor for x, y, width
 * and height, whose getter and setter know the part.  The other members are
 * DOMRectReadOnly's (bind_geometry_inherit).
 */
int
bind_geometry_install(
	struct bind_window *window)
{
	const struct geometry_rect_member *member;
	struct vm_realm *realm;
	vm_value getter;
	struct vm_function *setter;
	struct vm_accessor *accessor;
	char function_name[16];
	vm_value setter_value;
	struct vm_function *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &getter);

	/* Each member of the table, whose getter and setter are named "get NAME" and "set NAME". */
	realm = window->realm;
	for (member = geometry_rect_members; member->name != NULL; member++) {
		if (!member->writable)
			continue;
		(void)snprintf(function_name, sizeof(function_name), "get %s", member->name);
		status = js_builtin_function(realm, function_name, 0, geometry_rect_get, NULL, &made);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		getter = vm_value_cell(made);
		vm_function_of(getter)->data = vm_value_int32(member->part);

		/* The setter. */
		(void)snprintf(function_name, sizeof(function_name), "set %s", member->name);
		status = js_builtin_function(realm, function_name, 1, geometry_rect_set, NULL, &setter);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		setter->data = vm_value_int32(member->part);
		setter_value = vm_value_cell(setter);

		/* The accessor on the prototype. */
		accessor = vm_accessor_create(realm->heap, getter, setter_value);
		if (accessor == NULL)
			return vm_pin_return(window->realm->heap, mark, ENOMEM);
		status = js_builtin_value(realm, window->prototypes[BIND_DOM_RECT], member->name, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Succeeded: the prototype has every member. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Makes DOMRect inherit from DOMRectReadOnly, both its prototype and its
 * interface object, and gives the interface object DOMRect's own static
 * fromRect.  It is called once the table has made DOMRectReadOnly.
 */
int
bind_geometry_inherit(
	struct bind_window *window,
	const vm_value *constructors)
{
	const struct surface_interface *entry;
	const struct surface_member *named;
	struct vm_realm *realm;
	vm_value constructor;
	struct vm_object *prototype;
	uint32_t number;
	uint32_t index;
	int done;
	struct vm_object *made;
	size_t mark;
	int status;

	/* DOMRectReadOnly, which the table made at once. */
	realm = window->realm;
	status = bind_surface_number("DOMRectReadOnly", &number);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &constructor);

	/* Its first members are the parts, in the order its getter reads them by. */
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return vm_pin_return(window->realm->heap, mark, EINVAL);
	for (index = 0; index < GEOMETRY_RECT_PARTS; index++) {
		named = bind_surface_entry_member(entry, index);
		if (named == NULL || strcmp(named->name, geometry_rect_members[index].name) != 0)
			return vm_pin_return(window->realm->heap, mark, EINVAL);
	}
	status = bind_surface_object(window, number, &made);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	constructor = vm_value_cell(made);
	status = bind_surface_prototype(window, number, &prototype);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* DOMRect's prototype and interface object inherit from it. */
	status = vm_set_prototype(realm, window->prototypes[BIND_DOM_RECT], prototype, &done);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (!done)
		return vm_pin_return(window->realm->heap, mark, EINVAL);
	status = vm_set_prototype(realm, vm_object_of(vm_object_elements(vm_object_of(*constructors))[BIND_DOM_RECT]), vm_object_of(constructor), &done);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (!done)
		return vm_pin_return(window->realm->heap, mark, EINVAL);

	/* The static of DOMRect's own. */
	status = bind_define_operation(realm, vm_object_of(vm_object_elements(vm_object_of(*constructors))[BIND_DOM_RECT]), "fromRect", 0, geometry_rect_from_rect);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: DOMRect is a DOMRectReadOnly. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Reports the rectangle an element takes in the viewport
 * (getBoundingClientRect): the union of the rectangles getClientRects lists
 * for an inline element, else its box's border box.
 */
int
bind_get_bounding_client_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct bind_box box;
	struct bind_rect local[64];
	struct bind_rect *parts;
	struct bind_rect rect;
	double scroll_x;
	double scroll_y;
	size_t lines;
	int found;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element, and where it is on the page (nowhere without a box). */
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	found = geometry_box(window, element, &box);

	/* The viewport's rectangle: the scroll taken off, unless there is no box, which is all zero. */
	scroll_x = 0.0;
	scroll_y = 0.0;
	rect = box.drawn;
	if (found) {
		geometry_scroll(window, &scroll_x, &scroll_y);

		/* An inline element's rectangle is the union of those it lists, one for each line or piece. */
		status = geometry_line_rects(window, element, local, sizeof(local) / sizeof(local[0]), &parts, &lines);
		if (status != 0)
			return status;
		if (lines > 0U)
			geometry_rects_union(parts, lines, &rect);
		if (parts != local)
			free(parts);
	}

	/* Succeeded: the rectangle where it is painted. */
	status = geometry_rect_create(window, rect.x - scroll_x, rect.y - scroll_y, rect.width, rect.height, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Makes a DOMRectList of rectangles (DOMRect values): each an entry that is
 * not writable, made before the list's reserved field holds their number and
 * its policy is set.
 */
int
bind_rect_list_create(
	struct vm_realm *realm,
	const vm_value *rects,
	uint32_t count,
	vm_value *result)
{
	struct vm_value_list held;
	vm_value list;
	uint32_t index;
	size_t mark;
	int status;

	/* The rectangles stay where they are while their addresses are in the caller's array. */
	held.values = rects;
	held.count = count;
	status = vm_heap_add_tracer(realm->heap, vm_value_list_trace, &held);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list);

	/* An empty list. */
	list = vm_value_cell(geometry_rect_list_begin(realm));
	if (list == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto done;
	}

	/* Its entries, then its number and its policy. */
	for (index = 0; index < count; index++) {
		status = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32((int32_t)index), rects[index], VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
		if (status != 0)
			goto done;
	}

	/* Succeeded: the list. */
	geometry_rect_list_end(vm_object_of(list), count, result);
	status = 0;

done:
	vm_heap_remove_tracer(realm->heap, vm_value_list_trace, &held);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/* Makes an empty DOMRectList, to which the entries are added before geometry_rect_list_end. */
static struct vm_object *
geometry_rect_list_begin(
	struct vm_realm *realm)
{
	struct bind_window *window;
	struct vm_object *list;

	window = bind_window_of(realm);
	list = vm_object_create(realm->heap, window->prototypes[BIND_DOM_RECT_LIST]);
	if (list == NULL)
		return NULL;
	list->kind = VM_KIND_PLATFORM;
	return list;
}

/* Finishes a DOMRectList made by geometry_rect_list_begin: its number of entries, then its policy. */
static void
geometry_rect_list_end(
	struct vm_object *list,
	uint32_t count,
	vm_value *result)
{
	/* The caller may have an array that was replaced. */
	list = vm_object_now(list);

	/* The list is the array with the list's own names. */
	list->reserved = count;
	list->native_operations = &geometry_rect_list_native;
	*result = vm_value_cell(list);
}

/*
 * Asks the host for the rectangles an inline element lists, in pixels of the
 * page: into local when room is enough, else asked once more into an array
 * made with room for them all (up to GEOMETRY_RECTS_MAX), which the caller
 * frees when *parts is not local.  *lines is 0 for an element whose one box
 * is its rectangle.
 */
static int
geometry_line_rects(
	struct bind_window *window,
	struct dom_element *element,
	struct bind_rect *local,
	size_t room,
	struct bind_rect **parts,
	size_t *lines)
{
	struct bind_rect *made;
	size_t capacity;

	/* The first room of them, and how many there are. */
	*parts = local;
	*lines = 0;
	if (window->host.node_rects == NULL ||
	    !window->host.node_rects(window->host.context, &element->node, local, room, lines)) {
		*lines = 0;
		return 0;
	}
	if (*lines <= room)
		return 0;

	/* More than the room: asked again with room for them all. */
	capacity = *lines < GEOMETRY_RECTS_MAX ? *lines : GEOMETRY_RECTS_MAX;
	made = malloc(capacity * sizeof(*made));
	if (made == NULL) {
		*lines = 0;
		return ENOMEM;
	}
	*parts = made;
	*lines = 0;
	if (!window->host.node_rects(window->host.context, &element->node, made, capacity, lines))
		*lines = 0;
	if (*lines > capacity)
		*lines = capacity;

	/* Succeeded: the rectangles. */
	return 0;
}

/*
 * Unites rectangles into the one around them: an empty one (no width or no
 * height) counts only while every one before it is empty too, so the last of
 * them stands when all are empty.
 */
static void
geometry_rects_union(
	const struct bind_rect *parts,
	size_t lines,
	struct bind_rect *rect)
{
	double right;
	double bottom;
	size_t index;

	/* The first, then each of the rest. */
	*rect = parts[0];
	for (index = 1; index < lines; index++) {
		/* An empty union takes the next one whole; an empty one adds nothing to a union that is not. */
		if (rect->width <= 0.0 || rect->height <= 0.0) {
			*rect = parts[index];
			continue;
		}
		if (parts[index].width <= 0.0 || parts[index].height <= 0.0)
			continue;

		/* The far edges, then the near edges and the size between them. */
		right = fmax(rect->x + rect->width, parts[index].x + parts[index].width);
		bottom = fmax(rect->y + rect->height, parts[index].y + parts[index].height);
		rect->x = fmin(rect->x, parts[index].x);
		rect->y = fmin(rect->y, parts[index].y);
		rect->width = right - rect->x;
		rect->height = bottom - rect->y;
	}
}

/*
 * Lists the rectangles of an element's boxes in the viewport
 * (getClientRects): those the page lists for an inline element (one for
 * each line, or for each piece of its content when it has no box of its
 * own), else one for an element with a box, and none for one without.
 */
int
bind_get_client_rects(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct bind_box box;
	vm_value list;
	struct bind_rect local[64];
	struct bind_rect *parts;
	vm_value rect;
	double scroll_x;
	double scroll_y;
	size_t lines;
	size_t index;
	int found;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element and its box. */
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	found = geometry_box(window, element, &box);

	/* An element without a box has no rectangle. */
	if (!found)
		return bind_rect_list_create(realm, NULL, 0U, result);

	/* An inline element lists one rectangle for each line it is on. */
	geometry_scroll(window, &scroll_x, &scroll_y);
	status = geometry_line_rects(window, element, local, sizeof(local) / sizeof(local[0]), &parts, &lines);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list);
	list = VM_VALUE_EMPTY;
	vm_pin_local(realm->heap, &rect);

	/* Each rectangle goes into the list as it is made, which keeps it for the collector. */
	if (lines > 0U) {
		list = vm_value_cell(geometry_rect_list_begin(realm));
		status = list == VM_VALUE_EMPTY ? ENOMEM : 0;
		for (index = 0; status == 0 && index < lines; index++) {
			status = geometry_rect_create(window, parts[index].x - scroll_x, parts[index].y - scroll_y, parts[index].width, parts[index].height, &rect);
			if (status == 0)
				status = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32((int32_t)index), rect, VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
		}
		if (parts != local)
			free(parts);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		geometry_rect_list_end(vm_object_of(list), (uint32_t)lines, result);
		return vm_pin_return(realm->heap, mark, 0);
	}
	if (parts != local)
		free(parts);

	/* The rectangle in the viewport, where it is painted. */
	status = geometry_rect_create(window, box.drawn.x - scroll_x, box.drawn.y - scroll_y, box.drawn.width, box.drawn.height, &rect);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the list. */
	status = bind_rect_list_create(realm, &rect, 1U, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Gives the size of an element's content box in the element's own CSS
 * pixels, as the page is laid out now; 0 by 0 for an element without a box.
 */
void
bind_geometry_content_size(
	struct bind_window *window,
	struct dom_element *element,
	double *width,
	double *height)
{
	struct bind_box box;
	int found;

	/* The box. */
	*width = 0;
	*height = 0;
	found = geometry_box(window, element, &box);
	if (!found)
		return;

	/* What is inside its borders and paddings. */
	*width = fmax(box.width - box.border_left - box.border_right - box.padding_left - box.padding_right, 0.0);
	*height = fmax(box.height - box.border_top - box.border_bottom - box.padding_top - box.padding_bottom, 0.0);

	/* In the element's own pixels under a zoom. */
	if (box.zoom > 0.0 && box.zoom != 1.0) {
		*width /= box.zoom;
		*height /= box.zoom;
	}
}

/* Reports the width of an element's padding box, or the viewport's for the root (clientWidth). */
int
bind_client_width(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_CLIENT_WIDTH, result);
	if (status != 0)
		return status;

	/* Succeeded: the width. */
	return 0;
}

/* Reports the height of an element's padding box, or the viewport's for the root (clientHeight). */
int
bind_client_height(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_CLIENT_HEIGHT, result);
	if (status != 0)
		return status;

	/* Succeeded: the height. */
	return 0;
}

/*
 * Reports the zoom the element and those around it give by CSS (currentCSSZoom): 1 when the element has no box.
 */
int
bind_current_css_zoom(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct css_style *style;
	struct bind_box box;
	double zoom;
	int found;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an element has a zoom, and one with no box is not zoomed. */
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	zoom = 1.0;
	found = geometry_box(window, element, &box);
	if (found) {
		/* Its style (on the heap: it is large) has the product, over the zoom the whole document is under. */
		style = malloc(sizeof(*style));
		if (style == NULL)
			return ENOMEM;
		status = geometry_style_of(window, element, style);
		if (status == 0 && style->zoom_eff > 0.0f && style->zoom_base > 0.0f)
			zoom = style->zoom_eff / style->zoom_base;
		free(style);
		if (status != 0 && status != ENOENT)
			return status;
	}
	*result = vm_value_number(zoom);

	/* Succeeded: the zoom. */
	return 0;
}

/* Reports the width of an element's top border (clientTop). */
int
bind_client_top(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_CLIENT_TOP, result);
	if (status != 0)
		return status;

	/* Succeeded: the border. */
	return 0;
}

/* Reports the width of an element's left border (clientLeft). */
int
bind_client_left(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_CLIENT_LEFT, result);
	if (status != 0)
		return status;

	/* Succeeded: the border. */
	return 0;
}

/* Reports the width of what an element scrolls over, or the document's for the root (scrollWidth). */
int
bind_scroll_width(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_SCROLL_WIDTH, result);
	if (status != 0)
		return status;

	/* Succeeded: the width. */
	return 0;
}

/* Reports the height of what an element scrolls over, or the document's for the root (scrollHeight). */
int
bind_scroll_height(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_SCROLL_HEIGHT, result);
	if (status != 0)
		return status;

	/* Succeeded: the height. */
	return 0;
}

/* Reports how far an element is scrolled down, the document's for the root (scrollTop). */
int
bind_scroll_top(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_SCROLL_TOP, result);
	if (status != 0)
		return status;

	/* Succeeded: the distance. */
	return 0;
}

/* Reports how far an element is scrolled across, the document's for the root (scrollLeft). */
int
bind_scroll_left(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_SCROLL_LEFT, result);
	if (status != 0)
		return status;

	/* Succeeded: the distance. */
	return 0;
}

/*
 * Takes a new scroll position for an element (the setter of scrollTop and
 * scrollLeft), which is ignored: boxes do not scroll in this pass, and the
 * document is scrolled by its viewer.
 */
int
bind_scroll_position_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	double position;
	double scroll_x;
	double scroll_y;
	int view;
	int status;

	/* The element, and the number, whose conversion may throw. */
	*result = VM_VALUE_UNDEFINED;
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 0), &position);
	if (status != 0)
		return status;

	/* The root scrolls with the document; another element's content scrolls where it can. */
	window = bind_window_of(realm);
	view = geometry_view(window, element);
	if (view & GEOMETRY_VIEW_STILL)
		return 0;
	if (view & GEOMETRY_VIEW_SCROLL) {
		geometry_scroll(window, &scroll_x, &scroll_y);
		(void)geometry_scroll_move(window, geometry_finite(position), scroll_y, 1U, 0, SCROLL_AUTO);
		return 0;
	}
	(void)geometry_element_scroll(window, element, position * geometry_element_zoom(window, element), 1, 0.0, 0, 0, SCROLL_AUTO, NULL);

	/* Succeeded: the content is scrolled. */
	return 0;
}

/* Reports the width of an element's border box (offsetWidth). */
int
bind_offset_width(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_OFFSET_WIDTH, result);
	if (status != 0)
		return status;

	/* Succeeded: the width. */
	return 0;
}

/* Reports the height of an element's border box (offsetHeight). */
int
bind_offset_height(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The measure. */
	status = geometry_measure(realm, this_value, GEOMETRY_OFFSET_HEIGHT, result);
	if (status != 0)
		return status;

	/* Succeeded: the height. */
	return 0;
}

/*
 * Takes a new scroll position for the root element (the setter of
 * scrollTop), which scrolls the document; any other element's is ignored.
 */
int
bind_scroll_top_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	double position;
	double scroll_x;
	double scroll_y;
	int view;
	int status;

	/* The element, and the number, whose conversion may throw. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 0), &position);
	if (status != 0)
		return status;

	/* The root scrolls with the document (in quirks mode the body does, and the root stays); another element's content scrolls where it can. */
	view = geometry_view(window, element);
	if (view & GEOMETRY_VIEW_STILL)
		return 0;
	if ((view & GEOMETRY_VIEW_SCROLL) == 0) {
		(void)geometry_element_scroll(window, element, 0.0, 0, position * geometry_element_zoom(window, element), 1, 0, SCROLL_AUTO, NULL);
		return 0;
	}

	/* Succeeded: the document scrolls down to it. */
	geometry_scroll(window, &scroll_x, &scroll_y);
	(void)geometry_scroll_move(window, scroll_x, geometry_finite(position), 2U, 0, SCROLL_AUTO);
	return 0;
}

/*
 * Reports the element an element's offsetTop and offsetLeft are measured
 * from, or null (offsetParent).
 */
int
bind_offset_parent(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *parent;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element and its offset parent. */
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = geometry_offset_parent(window, element, &parent);
	if (status != 0)
		return status;

	/* None is null. */
	if (parent == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: its object. */
	status = bind_wrap(window, &parent->node, result);
	if (status != 0)
		return status;
	return 0;
}

/* Reports how far an element's border box is below its offset parent's padding box (offsetTop). */
int
bind_offset_top(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The distance down. */
	status = geometry_offset(realm, this_value, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the distance. */
	return 0;
}

/* Reports how far an element's border box is right of its offset parent's padding box (offsetLeft). */
int
bind_offset_left(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The distance across. */
	status = geometry_offset(realm, this_value, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the distance. */
	return 0;
}

/*
 * Reports how far an element's border box is from the left (or, with top,
 * the top) of its document, in whole CSS pixels rounded down; 0 for an
 * element that has no box.
 */
double
bind_geometry_document_position(
	struct dom_element *element,
	int top)
{
	struct bind_window *window;
	struct bind_box box;
	double place;
	int connected;
	int found;

	/* Only a connected element of a live document has a box. */
	window = element->node.document->view;
	if (window == NULL || window->detached)
		return 0.0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0.0;
	found = geometry_box(window, element, &box);
	if (!found)
		return 0.0;

	/* A position past what a script's long holds is held at its end. */
	place = floor(top ? box.y : box.x);
	if (place > 2147483647.0)
		place = 2147483647.0;
	if (place < -2147483648.0)
		place = -2147483648.0;

	/* Succeeded: the whole pixels. */
	return place;
}

/*
 * Scrolls the document to a place: two numbers (across, down) or a
 * dictionary with left and top (window.scrollTo and window.scroll).
 */
int
bind_window_scroll_to(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double scroll_x;
	double scroll_y;
	double x;
	double y;
	int given_x;
	int given_y;
	int behavior;
	unsigned axes;
	int moving;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The place; a coordinate not given stays where it is. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = geometry_scroll_arguments(realm, args, count, &x, &y, &given_x, &given_y, &behavior);
	if (status != 0)
		return status;
	geometry_scroll(window, &scroll_x, &scroll_y);
	if (!given_x)
		x = scroll_x;
	if (!given_y)
		y = scroll_y;

	/* Succeeded: the document scrolls there. */
	axes = 0U;
	if (given_x)
		axes |= 1U;
	if (given_y)
		axes |= 2U;
	moving = geometry_scroll_move(window, x, y, axes, 0, behavior);
	if (moving)
		*result = VM_VALUE_TRUE;
	return 0;
}

/*
 * Scrolls the document by a distance: two numbers (across, down) or a
 * dictionary with left and top (window.scrollBy).
 */
int
bind_window_scroll_by(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double scroll_x;
	double scroll_y;
	double x;
	double y;
	int given_x;
	int given_y;
	int behavior;
	unsigned axes;
	int moving;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The distance; a coordinate not given does not move. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = geometry_scroll_arguments(realm, args, count, &x, &y, &given_x, &given_y, &behavior);
	if (status != 0)
		return status;
	if (!given_x)
		x = 0.0;
	if (!given_y)
		y = 0.0;

	/* Succeeded: the document scrolls by it. */
	geometry_scroll(window, &scroll_x, &scroll_y);
	axes = 0U;
	if (given_x)
		axes |= 1U;
	if (given_y)
		axes |= 2U;
	moving = geometry_scroll_move(window, scroll_x + x, scroll_y + y, axes, 1, behavior);
	if (moving)
		*result = VM_VALUE_TRUE;
	return 0;
}

/*
 * Scrolls an element's content to a place (Element's scrollTo and scroll):
 * the root element's is the document's; other boxes do not scroll.
 */
int
bind_element_scroll_to(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	double zoom;
	double x;
	double y;
	int given_x;
	int given_y;
	int view;
	int behavior;
	int moving;
	int status;

	/* The element and the place, whose conversion may throw. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = geometry_scroll_arguments(realm, args, count, &x, &y, &given_x, &given_y, &behavior);
	if (status != 0)
		return status;

	/* The root scrolls with the document (in quirks mode the body does, and the root stays); another element's content scrolls where it can. */
	view = geometry_view(window, element);
	if (view & GEOMETRY_VIEW_STILL)
		return 0;
	if ((view & GEOMETRY_VIEW_SCROLL) == 0) {
		zoom = geometry_element_zoom(window, element);
		moving = geometry_element_scroll(window, element, x * zoom, given_x, y * zoom, given_y, 0, behavior, NULL);
		if (moving)
			*result = VM_VALUE_TRUE;
		return 0;
	}

	/* Succeeded: the document scrolls. */
	status = vm_native_run(realm, bind_window_scroll_to, VM_VALUE_UNDEFINED, args, count, result);
	return status;
}

/*
 * Scrolls an element's content by a distance (Element's scrollBy): the
 * root element's is the document's; other boxes do not scroll.
 */
int
bind_element_scroll_by(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	double zoom;
	double x;
	double y;
	int given_x;
	int given_y;
	int view;
	int behavior;
	int moving;
	int status;

	/* The element and the distance, whose conversion may throw. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = geometry_scroll_arguments(realm, args, count, &x, &y, &given_x, &given_y, &behavior);
	if (status != 0)
		return status;

	/* The root scrolls with the document (in quirks mode the body does, and the root stays); another element's content scrolls where it can. */
	view = geometry_view(window, element);
	if (view & GEOMETRY_VIEW_STILL)
		return 0;
	if ((view & GEOMETRY_VIEW_SCROLL) == 0) {
		zoom = geometry_element_zoom(window, element);
		moving = geometry_element_scroll(window, element, element->scroll_x + x * zoom, given_x, element->scroll_y + y * zoom, given_y, 1, behavior, NULL);
		if (moving)
			*result = VM_VALUE_TRUE;
		return 0;
	}

	/* Succeeded: the document scrolls. */
	status = vm_native_run(realm, bind_window_scroll_by, VM_VALUE_UNDEFINED, args, count, result);
	return status;
}

/* The alignments scrollIntoView names. */
enum {
	ALIGN_START,
	ALIGN_END,
	ALIGN_CENTER,
	ALIGN_NEAREST,
	ALIGN_CENTER_IF_NEEDED,
	/* The middle, or the start of a target larger than its port. */
	ALIGN_CENTER_OR_START
};

/* How many frames a target is brought into view through (as page_frame_owner goes). */
#define GEOMETRY_FRAME_DEPTH	16

/* Reads a scrollIntoView alignment option ("start", "end", "center" or "nearest"); the default stays when it is absent. */
static int
geometry_align_option(
	struct vm_realm *realm,
	vm_value options,
	const char *name,
	int *align)
{
	struct vm_string *text;
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	status = bind_get_option(realm, options, name, &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);
	status = bind_to_string(realm, value, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (vm_string_equal_ascii(text, "start"))
		*align = ALIGN_START;
	else if (vm_string_equal_ascii(text, "end"))
		*align = ALIGN_END;
	else if (vm_string_equal_ascii(text, "center"))
		*align = ALIGN_CENTER;
	else if (vm_string_equal_ascii(text, "nearest"))
		*align = ALIGN_NEAREST;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds how far a scroll container moves to put a target's span [t0, t1] where an alignment says in its scrollport [s0, s1]
 * (flip: the axis starts at the larger side).  The container's position grows by the result.
 */
static double
geometry_align_distance(
	int align,
	int flip,
	double t0,
	double t1,
	double s0,
	double s1)
{
	if (align == ALIGN_NEAREST) {
		/* Already filling or inside the port stays; otherwise the nearer edge. */
		if ((t0 < s0 && t1 > s1) || (t0 >= s0 && t1 <= s1))
			return 0.0;
		if ((t0 < s0 && t1 - t0 < s1 - s0) || (t1 > s1 && t1 - t0 > s1 - s0))
			return t0 - s0;
		return t1 - s1;
	}
	if (align == ALIGN_CENTER_IF_NEEDED) {
		/* Inside the port, or over all of it, stays; partly in, the nearer edge; out of it, the center. */
		if ((t0 >= s0 && t1 <= s1) || (t0 <= s0 && t1 >= s1))
			return 0.0;
		if (t1 > s0 && t0 < s1)
			return geometry_align_distance(ALIGN_NEAREST, flip, t0, t1, s0, s1);
		return (t0 + t1) / 2.0 - (s0 + s1) / 2.0;
	}
	if (align == ALIGN_CENTER_OR_START && t1 - t0 > s1 - s0)
		align = ALIGN_START;
	if (align == ALIGN_CENTER || align == ALIGN_CENTER_OR_START)
		return (t0 + t1) / 2.0 - (s0 + s1) / 2.0;
	if ((align == ALIGN_START) != (flip != 0))
		return t0 - s0;
	return t1 - s1;
}

/*
 * Scrolls the scroll containers around an element, then the document, so the element is in view (scrollIntoView):
 * the block edge named at "start" (the default; true), "end" (false), "center" or "nearest", and the inline edge likewise
 * (nearest by default).  An element without a box does not move anything.
 */
int
bind_scroll_into_view(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	vm_value argument;
	int block_align;
	int inline_align;
	int behavior;
	int moving;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);

	/* The element and where its edges go. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	argument = js_argument(args, count, 0);
	block_align = ALIGN_START;
	inline_align = ALIGN_NEAREST;
	behavior = SCROLL_AUTO;
	if (vm_value_is_object(argument)) {
		status = geometry_scroll_behavior(realm, argument, &behavior);
		if (status == 0)
			status = geometry_align_option(realm, argument, "block", &block_align);
		if (status == 0)
			status = geometry_align_option(realm, argument, "inline", &inline_align);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	} else if (argument == VM_VALUE_FALSE) {
		block_align = ALIGN_END;
	}

	/* Succeeded: the element's scroll containers, document and frames move; true when one of them moves by itself. */
	moving = geometry_reveal(window, element, NULL, block_align, inline_align, behavior, 0);
	if (moving)
		*result = VM_VALUE_TRUE;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Scrolls as scrollIntoView does an element that is not wholly in view (scrollIntoViewIfNeeded): to the middle, or with
 * false to the nearest edge.
 */
int
bind_scroll_into_view_if_needed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int align;
	int status;

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The middle, unless the argument is given and false. */
	align = ALIGN_CENTER_IF_NEEDED;
	if (count != 0U && args[0] != VM_VALUE_UNDEFINED && !vm_to_boolean(args[0]))
		align = ALIGN_NEAREST;

	/* Succeeded: the element's scroll containers, document and frames moved. */
	(void)geometry_reveal(bind_window_of(realm), element, NULL, align, align, SCROLL_AUTO, 0);
	return 0;
}

/*
 * Finds where a target is in its window's document, in CSS pixels: the anchor's border box, or the part of it that
 * starts part[0], part[1] from its top left and is part[2] by part[3] (part NULL for all of it).  With a caret, the
 * target is the caret's line, one pixel wide, and the anchor, which holds it, only tells how it scrolls; drawn is then
 * where the transforms paint it (geometry_painted takes it).  Reports whether the target is there to be found.
 */
static int
geometry_target(
	struct bind_window *window,
	struct dom_element *anchor,
	const struct geometry_caret *caret,
	const double *part,
	struct bind_box *box)
{
	struct bind_rect rect;
	struct bind_rect painted;
	int found;

	found = geometry_box(window, anchor, box);
	if (!found)
		return 0;
	if (caret != NULL) {
		if (window->host.caret_rect == NULL)
			return 0;
		memset(&rect, 0, sizeof(rect));
		memset(&painted, 0, sizeof(painted));
		found = window->host.caret_rect(window->host.context, caret->node, caret->offset, 0, &rect);
		if (found)
			found = window->host.caret_rect(window->host.context, caret->node, caret->offset, 1, &painted);
		if (!found)
			return 0;
		if (caret->end != NULL) {
			geometry_span(window, caret, 0, &rect);
			geometry_span(window, caret, 1, &painted);
		}
		/* The caret is a bar across its line, a pixel thick: a vertical line's has a width and no height. */
		box->x = rect.x;
		box->y = rect.y;
		box->width = rect.width;
		if (box->width < 1.0)
			box->width = 1.0;
		box->height = rect.height;
		if (box->height < 1.0)
			box->height = 1.0;
		box->drawn = painted;
		if (box->drawn.width < 1.0)
			box->drawn.width = 1.0;
		if (box->drawn.height < 1.0)
			box->drawn.height = 1.0;
	} else if (part != NULL) {
		box->x += part[0];
		box->y += part[1];
		box->width = part[2];
		box->height = part[3];
	}
	return 1;
}

/*
 * Grows the start caret's rectangle down to the caret at the end of a span of text (one not laid out leaves it), and
 * in vertical lines, whose carets have a width, also across to it.
 */
static void
geometry_span(
	struct bind_window *window,
	const struct geometry_caret *caret,
	int painted,
	struct bind_rect *rect)
{
	struct bind_rect end;
	double top;
	double bottom;
	double left;
	double right;
	int found;

	memset(&end, 0, sizeof(end));
	found = window->host.caret_rect(window->host.context, caret->end, caret->end_offset, painted, &end);
	if (!found)
		return;

	/* From the higher top to the lower bottom. */
	top = rect->y < end.y ? rect->y : end.y;
	bottom = rect->y + rect->height;
	if (end.y + end.height > bottom)
		bottom = end.y + end.height;
	rect->y = top;
	rect->height = bottom - top;

	/* A vertical line's carets have a width: the span also goes from the leftmost side to the rightmost. */
	if (rect->width <= 0.0 && end.width <= 0.0)
		return;
	left = rect->x < end.x ? rect->x : end.x;
	right = rect->x + rect->width;
	if (end.x + end.width > right)
		right = end.x + end.width;
	rect->x = left;
	rect->width = right - left;
}

/* Takes a caret's painted place, which geometry_target left in drawn, for where it is. */
static void
geometry_painted(
	struct bind_box *box)
{
	box->x = box->drawn.x;
	box->y = box->drawn.y;
	box->width = box->drawn.width;
	box->height = box->drawn.height;
}

/*
 * Scrolls so that an element is in view, as scrollIntoView and focus() do: the scroll containers around it, nearest first,
 * then its document, then, for an element of an iframe's
 * document, the same in the document the iframe is in, for the part of the iframe's content box the element is in.  An element without a box moves nothing.
 * The target is taken with its scroll-margin and each port less its scroll-padding; focus() aligns a target out of view
 * as its scroll-snap-align says.
 * With a caret, element is a box around it, and the caret is what is brought into view: the element itself may be the
 * scroll container that moves.
 * behavior (SCROLL_*) says whether each scroll container that moves, and the document, goes there by itself; the ones
 * around it are measured as if it had.  Returns whether any of them moves by itself.
 */
static int
geometry_reveal(
	struct bind_window *window,
	struct dom_element *element,
	const struct geometry_caret *caret,
	int block_align,
	int inline_align,
	int behavior,
	int stay)
{
	struct bind_window *parent;
	struct dom_element *anchor;
	struct dom_element *scroller;
	struct dom_element *frame;
	const struct dom_element *reached;
	const struct dom_node *walk;
	const double *part;
	struct bind_box box;
	struct bind_box port;
	double piece[4];
	double scroll_x;
	double scroll_y;
	double width;
	double height;
	double left;
	double top;
	double right;
	double bottom;
	double s0;
	double s1;
	double t0;
	double t1;
	double dx;
	double dy;
	int x_align;
	int y_align;
	int depth;
	int escape;
	int pinned;
	int skip;
	int moving;
	int moved;
	double ahead[2];

	/* The content it is in is shown where content-visibility auto skips it. */
	if (window->host.scroll_reveal != NULL)
		window->host.scroll_reveal(window->host.context, &element->node);
	anchor = element;
	part = NULL;
	moving = 0;
	for (depth = 0; depth < GEOMETRY_FRAME_DEPTH; depth++) {
		/* What the scroll that moves by itself has yet to go in this document. */
		ahead[0] = 0.0;
		ahead[1] = 0.0;

		/* Nothing moves for a target without a box. */
		if (!geometry_target(window, anchor, caret, part, &box))
			return moving;

		/* The scroll containers around it that move it, nearest first (the root and the body scroll with the document), up to one in the top layer. */
		escape = box.out_of_flow;
		pinned = box.viewport_fixed;
		reached = anchor;
		walk = dom_flat_parent(&anchor->node);

		/* A caret moves with its own box's scroll as well, so that box is walked first. */
		if (caret != NULL) {
			escape = 0;
			reached = NULL;
			walk = &anchor->node;
		}
		for (;
		     walk != NULL && (reached == NULL || reached->popover_open == 0);
		     walk = dom_flat_parent(walk)) {
			if (walk->type != DOM_ELEMENT)
				continue;
			scroller = (struct dom_element *)walk;
			reached = scroller;
			if (!geometry_box(window, scroller, &port))
				continue;

			/* A box out of the flow moves with the scroll containers from its containing block out. */
			if ((escape == CSS_POSITION_FIXED && port.contains_fixed) || (escape == CSS_POSITION_ABSOLUTE && port.contains_absolute))
				escape = 0;
			skip = escape != 0;
			if (escape == 0)
				escape = port.out_of_flow;
			if (skip || walk->parent == &window->document->node)
				continue;
			if (!port.block || !port.scrolls || !geometry_scroll_box(window, scroller, &port))
				continue;
			if (!geometry_target(window, anchor, caret, part, &box))
				return moving;

			/* A scroller no transform draws elsewhere sees the caret where the transforms inside it paint it. */
			if (caret != NULL && port.drawn.x == port.x && port.drawn.y == port.y && port.drawn.width == port.width && port.drawn.height == port.height)
				geometry_painted(&box);
			if (caret == NULL && part == NULL)
				geometry_snap_area(&box);
			box.x -= ahead[0];
			box.y -= ahead[1];

			/* The block axis is the vertical one in a horizontal writing mode. */
			x_align = port.scroll_vertical ? block_align : inline_align;
			y_align = port.scroll_vertical ? inline_align : block_align;

			/* Across, the port being the padding box less scroll-padding. */
			t0 = box.x;
			t1 = box.x + box.width;
			s0 = port.x + port.border_left;
			s1 = port.x + port.width - port.border_right;
			geometry_port(&s0, &s1, port.scroll_padding[3], port.scroll_padding[1]);
			dx = geometry_align_distance(x_align, port.scroll_flip_x, t0, t1, s0, s1);

			/* And down. */
			t0 = box.y;
			t1 = box.y + box.height;
			s0 = port.y + port.border_top;
			s1 = port.y + port.height - port.border_bottom;
			geometry_port(&s0, &s1, port.scroll_padding[0], port.scroll_padding[2]);
			dy = geometry_align_distance(y_align, port.scroll_flip_y, t0, t1, s0, s1);
			moved = geometry_element_scroll(window, scroller, scroller->scroll_x + dx, 1, scroller->scroll_y + dy, 1, 0, behavior, ahead);
			if (moved)
				moving = 1;
		}

		/* The document scrolls too (not for a target fixed to the viewport, which its scroll does not move). */
		if (!geometry_target(window, anchor, caret, part, &box))
			return moving;
		if (caret != NULL)
			geometry_painted(&box);
		if (caret == NULL && part == NULL)
			geometry_snap_area(&box);
		box.x -= ahead[0];
		box.y -= ahead[1];
		if (!pinned) {
			moved = geometry_reveal_document(window, &box, block_align, inline_align, behavior);
			if (moved)
				moving = 1;
		}

		/* A target fixed to its iframe's viewport leaves the documents around the iframe where they are. */
		if (pinned && caret == NULL && part == NULL)
			return moving;

		/* An iframe's document: the iframe that shows it, in its own document, takes the target on (unless it stays). */
		if (stay)
			return moving;
		frame = window->frame;
		if (frame == NULL || bind_frame_child(&frame->node) != window || frame->node.document == NULL)
			return moving;
		parent = frame->node.document->view;
		if (parent == NULL || parent == window)
			return moving;
		if (!geometry_box(parent, frame, &port))
			return moving;

		/* Where the target is in the iframe's viewport, after its document has scrolled to show it. */
		if (!geometry_target(window, anchor, caret, part, &box))
			return moving;
		if (caret != NULL)
			geometry_painted(&box);
		geometry_scroll(window, &scroll_x, &scroll_y);
		box.x -= scroll_x;
		box.y -= scroll_y;

		/* The part of the iframe's content box the target is in (all of it when the target is outside). */
		width = port.width - port.border_left - port.padding_left - port.border_right - port.padding_right;
		height = port.height - port.border_top - port.padding_top - port.border_bottom - port.padding_bottom;
		left = box.x < 0.0 ? 0.0 : box.x;
		top = box.y < 0.0 ? 0.0 : box.y;
		right = box.x + box.width > width ? width : box.x + box.width;
		bottom = box.y + box.height > height ? height : box.y + box.height;
		if (right <= left || bottom <= top) {
			left = 0.0;
			top = 0.0;
			right = width;
			bottom = height;
		}
		piece[0] = port.border_left + port.padding_left + left;
		piece[1] = port.border_top + port.padding_top + top;
		piece[2] = right - left;
		piece[3] = bottom - top;
		part = piece;
		anchor = frame;
		window = parent;
		caret = NULL;
	}

	/* Succeeded: the frames as far as a target is brought through are in view. */
	return moving;
}

/* Grows a target's box by its scroll-margin (negative margins leave no length, not less). */
static void
geometry_snap_area(
	struct bind_box *box)
{
	box->x -= box->scroll_margin[3];
	box->width += box->scroll_margin[3] + box->scroll_margin[1];
	if (box->width < 0.0)
		box->width = 0.0;
	box->y -= box->scroll_margin[0];
	box->height += box->scroll_margin[0] + box->scroll_margin[2];
	if (box->height < 0.0)
		box->height = 0.0;
}

/* Shrinks a span of a scrollport by the scroll-padding of its two sides; one that turns inside out is its middle. */
static void
geometry_port(
	double *s0,
	double *s1,
	double near_pad,
	double far_pad)
{
	*s0 += near_pad;
	*s1 -= far_pad;
	if (*s0 > *s1) {
		*s0 = (*s0 + *s1) / 2.0;
		*s1 = *s0;
	}
}

/*
 * Scrolls a window's document so that a box of it (in its document's pixels) is in view, in a port that is the viewport
 * less the root element's scroll-padding; the host keeps the scroll inside what the document can be scrolled.
 */
static int
geometry_reveal_document(
	struct bind_window *window,
	const struct bind_box *box,
	int block_align,
	int inline_align,
	int behavior)
{
	struct dom_node *root;
	struct bind_box held;
	double scroll_x;
	double scroll_y;
	double s0;
	double s1;
	double t0;
	double t1;
	unsigned axes;
	double x;
	double y;
	int x_align;
	int y_align;
	int moving;

	/* The root element gives the padding and the way the document scrolls (nothing of either without a box). */
	for (root = window->document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;
	memset(&held, 0, sizeof(held));
	if (root != NULL && !geometry_box(window, (struct dom_element *)root, &held))
		memset(&held, 0, sizeof(held));
	x_align = held.vertical ? block_align : inline_align;
	y_align = held.vertical ? inline_align : block_align;
	geometry_scroll(window, &scroll_x, &scroll_y);

	/* Across. */
	t0 = box->x;
	t1 = box->x + box->width;
	s0 = scroll_x;
	s1 = scroll_x + window->viewport_width;
	geometry_port(&s0, &s1, held.scroll_padding[3], held.scroll_padding[1]);
	x = scroll_x + geometry_align_distance(x_align, held.scroll_flip_x, t0, t1, s0, s1);

	/* And down. */
	t0 = box->y;
	t1 = box->y + box->height;
	s0 = scroll_y;
	s1 = scroll_y + window->viewport_height;
	geometry_port(&s0, &s1, held.scroll_padding[0], held.scroll_padding[2]);
	y = scroll_y + geometry_align_distance(y_align, held.scroll_flip_y, t0, t1, s0, s1);
	axes = 0U;
	if (x != scroll_x)
		axes |= 1U;
	if (y != scroll_y)
		axes |= 2U;

	/* A box in view already moves nothing, and a scroll under way goes on. */
	if (axes == 0U)
		return 0;
	moving = geometry_scroll_move(window, x, y, axes, 0, behavior);

	/* Succeeded: whether the document moves there by itself. */
	return moving;
}

/*
 * Brings a fragment's target to the start of its scroll containers and document, as scrollIntoView() does, its
 * scroll-margin and their scroll-padding and snap positions taken (bind.h); with stay, the frames above the
 * target's do not move.
 */
void
bind_scroll_target_into_view(
	struct bind_window *window,
	struct dom_element *element,
	int stay)
{
	(void)geometry_reveal(window, element, NULL, ALIGN_START, ALIGN_NEAREST, SCROLL_AUTO, stay);
}

/* Brings a focused element into view as focus() does (bind.h). */
void
bind_scroll_focus_into_view(
	struct bind_window *window,
	struct dom_element *element)
{
	(void)geometry_reveal(window, element, NULL, ALIGN_CENTER_IF_NEEDED, ALIGN_CENTER_IF_NEEDED, SCROLL_AUTO, 0);
}

/* Brings the caret, the focus end of the selection, into view (bind.h). */
void
bind_scroll_caret_into_view(
	struct bind_window *window)
{
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	int backward;
	int found;

	/* The focus of a selection, moved to the nearer edge. */
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return;
	if (backward)
		geometry_reveal_place(window, start, start_offset, ALIGN_NEAREST);
	else
		geometry_reveal_place(window, end, end_offset, ALIGN_NEAREST);
}

/* Brings a place in a document's text into view as focus() does an element (bind.h). */
void
bind_scroll_place_into_view(
	struct bind_window *window,
	struct dom_node *node,
	uint32_t offset)
{
	geometry_reveal_place(window, node, offset, ALIGN_CENTER_IF_NEEDED);
}

/*
 * Brings a span of a document's text to the middle of its ports (to their
 * start one larger than they are), and as little across as shows it; with
 * stay, the frames above the text's do not move (bind.h).
 */
void
bind_scroll_range_into_view(
	struct bind_window *window,
	struct dom_node *node,
	uint32_t offset,
	struct dom_node *end,
	uint32_t end_offset,
	int stay)
{
	struct geometry_caret caret;
	struct dom_node *walk;
	struct bind_box box;
	int found;

	/* A host that says where a caret is. */
	if (window->host.caret_rect == NULL)
		return;
	memset(&caret, 0, sizeof(caret));
	caret.node = node;
	caret.offset = offset;
	caret.end = end;
	caret.end_offset = end_offset;

	/* The first element around the start that has a box. */
	for (walk = node; walk != NULL; walk = dom_flat_parent(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		found = geometry_box(window, (struct dom_element *)walk, &box);
		if (found)
			break;
	}
	if (walk == NULL)
		return;
	(void)geometry_reveal(window, (struct dom_element *)walk, &caret, ALIGN_CENTER_OR_START, ALIGN_NEAREST, SCROLL_AUTO, stay);
}

/*
 * Scrolls the containers, the document and the frames so that a place in a
 * node is in view, aligned one way across and down; a host that does not say
 * where a caret is moves nothing.
 */
static void
geometry_reveal_place(
	struct bind_window *window,
	struct dom_node *node,
	uint32_t offset,
	int align)
{
	struct geometry_caret caret;
	struct dom_node *walk;
	struct bind_box box;
	int found;

	/* A host that says where a caret is. */
	if (window->host.caret_rect == NULL)
		return;
	memset(&caret, 0, sizeof(caret));
	caret.node = node;
	caret.offset = offset;

	/* The first element around the place that has a box. */
	for (walk = node; walk != NULL; walk = dom_flat_parent(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		found = geometry_box(window, (struct dom_element *)walk, &box);
		if (found)
			break;
	}
	if (walk == NULL)
		return;

	/* The place's rectangle is what is brought into view, at once: the caret, and the search's find, do not glide. */
	(void)geometry_reveal(window, (struct dom_element *)walk, &caret, align, align, SCROLL_INSTANT, 0);
}

/* Reports how far the document is scrolled across (scrollX and pageXOffset). */
int
bind_window_scroll_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double scroll_x;
	double scroll_y;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document's scroll, held within what it scrolls over now. */
	window = bind_window_of(realm);
	geometry_scroll_current(window, &scroll_x, &scroll_y);

	/* Succeeded: across. */
	*result = vm_value_number(scroll_x);
	return 0;
}

/* Reports how far the document is scrolled down (scrollY and pageYOffset). */
int
bind_window_scroll_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double scroll_x;
	double scroll_y;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document's scroll, held within what it scrolls over now. */
	window = bind_window_of(realm);
	geometry_scroll_current(window, &scroll_x, &scroll_y);

	/* Succeeded: down. */
	*result = vm_value_number(scroll_y);
	return 0;
}

/*
 * Reports one of an element's client, scroll or offset measures, in whole
 * pixels as other browsers report them.
 */
static int
geometry_measure(
	struct vm_realm *realm,
	vm_value this_value,
	int part,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct bind_box box;
	double document_width;
	double document_height;
	double scroll_x;
	double scroll_y;
	double value;
	unsigned axes;
	int marquee;
	int found;
	int root;
	int size;
	int sized;
	int view;
	int status;

	/* The element, where it is, and whether it is the root, whose client area is the viewport. */
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	sized = part == GEOMETRY_SCROLL_WIDTH || part == GEOMETRY_SCROLL_HEIGHT;
	view = geometry_view(window, element);
	root = (view & GEOMETRY_VIEW_SCROLL) != 0;
	if (part == GEOMETRY_CLIENT_WIDTH || part == GEOMETRY_CLIENT_HEIGHT)
		root = (view & GEOMETRY_VIEW_CLIENT) != 0;

	/* A size that tells nothing of where the box is may be asked of the host alone (the root's client area needs no box). */
	size = 0;
	if (part == GEOMETRY_CLIENT_WIDTH || part == GEOMETRY_CLIENT_HEIGHT || part == GEOMETRY_OFFSET_WIDTH || part == GEOMETRY_OFFSET_HEIGHT)
		size = window->host.node_size != NULL;
	axes = 0U;
	if (part == GEOMETRY_OFFSET_WIDTH || (part == GEOMETRY_CLIENT_WIDTH && !root))
		axes = BIND_SIZE_WIDTH;
	else if (part == GEOMETRY_OFFSET_HEIGHT || (part == GEOMETRY_CLIENT_HEIGHT && !root))
		axes = BIND_SIZE_HEIGHT;
	if (size) {
		memset(&box, 0, sizeof(box));
		found = window->host.node_size(window->host.context, &element->node, axes, &box);
		if (!found)
			memset(&box, 0, sizeof(box));
	} else if (sized && !root)
		found = geometry_scroll_box(window, element, &box);
	else
		found = geometry_box(window, element, &box);

	/* The document's size, which the root's scroll measures report, and the scroll. */
	document_width = 0.0;
	document_height = 0.0;
	if (sized && root && window->frame != NULL && window->host.child_document_size != NULL)
		window->host.child_document_size(window->host.context, window, &document_width, &document_height);
	else if (sized && root && window->frame == NULL && window->host.document_size != NULL)
		window->host.document_size(window->host.context, &document_width, &document_height);
	geometry_scroll(window, &scroll_x, &scroll_y);

	/* Chooses the measure. */
	marquee = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_MARQUEE);
	value = 0.0;
	switch (part) {
	case GEOMETRY_CLIENT_WIDTH:
	case GEOMETRY_SCROLL_WIDTH:
		/* The padding box's width, the viewport's for the root, and nothing for an inline box. */
		if (root) {
			value = window->viewport_width;
		} else if (found && box.table) {
			value = box.offset.width;
		} else if (found && box.block) {
			value = box.width - box.border_left - box.border_right;
		}

		/* The root scrolls over the document when it is wider; another block over its content's overflow. */
		if (part == GEOMETRY_SCROLL_WIDTH && root && document_width > value)
			value = document_width;
		if (part == GEOMETRY_SCROLL_WIDTH && !root && found && box.block && box.scroll_width > value)
			value = box.scroll_width;
		break;
	case GEOMETRY_CLIENT_HEIGHT:
	case GEOMETRY_SCROLL_HEIGHT:
		/* The padding box's height, the viewport's for the root, and nothing for an inline box. */
		if (root) {
			value = window->viewport_height;
		} else if (found && box.table) {
			value = box.offset.height;
		} else if (found && box.block) {
			value = box.height - box.border_top - box.border_bottom;
		}

		/* The root scrolls over the document when it is taller. */
		if (part == GEOMETRY_SCROLL_HEIGHT && root && document_height > value)
			value = document_height;
		if (part == GEOMETRY_SCROLL_HEIGHT && !root && found && box.block && box.scroll_height > value)
			value = box.scroll_height;
		break;
	case GEOMETRY_CLIENT_TOP:
		/* The top border of a block, which a table's area holds. */
		if (found && box.block && !box.table)
			value = box.border_top;
		break;
	case GEOMETRY_CLIENT_LEFT:
		/* The left border of a block, which a table's area holds. */
		if (found && box.block && !box.table)
			value = box.border_left;
		break;
	case GEOMETRY_SCROLL_TOP:
		/* The root scrolls with the document; another element by what it was scrolled to, while its box scrolls (the place is kept while it does not). */
		if (root)
			value = scroll_y;
		else if (found && box.block && box.scrolls)
			value = marquee ? 0.0 : element->scroll_y;
		break;
	case GEOMETRY_SCROLL_LEFT:
		/* The root scrolls with the document; another element by what it was scrolled to, while its box scrolls (not a marquee's motion). */
		if (root)
			value = scroll_x;
		else if (found && box.block && box.scrolls)
			value = marquee ? 0.0 : element->scroll_x;
		break;
	case GEOMETRY_OFFSET_WIDTH:
		/* The border box's width (an inline box's lines' together). */
		if (found)
			value = box.offset.width;
		break;
	default:
		/* The border box's height (an inline box's lines' together). */
		if (found)
			value = box.offset.height;
		break;
	}

	/*
	 * A zoomed element reports its box in its own pixels, as other browsers do: the measure is divided by the zoom it is
	 * under besides its document's.  What the root takes from the viewport or the document stays.
	 */
	if (found && box.zoom > 0.0 && box.zoom != 1.0 && geometry_measure_zoomed(part, root))
		value /= box.zoom;

	/* Succeeded: the measure in whole pixels. */
	*result = vm_value_number(geometry_round(value));
	return 0;
}

/* Tells whether a measure of an element is of its own box, so under its zoom (not the viewport's or the document's). */
static int
geometry_measure_zoomed(
	int part,
	int root)
{
	switch (part) {
	case GEOMETRY_CLIENT_WIDTH:
	case GEOMETRY_CLIENT_HEIGHT:
	case GEOMETRY_SCROLL_WIDTH:
	case GEOMETRY_SCROLL_HEIGHT:
	case GEOMETRY_SCROLL_TOP:
	case GEOMETRY_SCROLL_LEFT:
		return !root;
	default:
		return 1;
	}
}

/* Finds the element a geometry method's this value stands for, throwing a TypeError otherwise. */
static int
geometry_element_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	struct dom_node *node;
	int status;

	/* The node, which must be an element. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element. */
	*element = (struct dom_element *)node;
	return 0;
}

/*
 * Asks the host where an element is on the page; reports whether it has
 * a box (without one, the box is all zero).  What a block scrolls over is
 * left zero: geometry_scroll_box measures it.
 */
static int
geometry_box(
	struct bind_window *window,
	struct dom_element *element,
	struct bind_box *box)
{
	return geometry_box_with(window, element, box, 0);
}

/* The same with what a block scrolls over, which walks the boxes inside it. */
static int
geometry_scroll_box(
	struct bind_window *window,
	struct dom_element *element,
	struct bind_box *box)
{
	return geometry_box_with(window, element, box, 1);
}

/* Asks the host for an element's box, with what a block scrolls over when scroll is nonzero. */
static int
geometry_box_with(
	struct bind_window *window,
	struct dom_element *element,
	struct bind_box *box,
	int scroll)
{
	int (*ask)(void *context, struct dom_node *node, struct bind_box *box);
	int found;

	/* Nothing until the host says. */
	memset(box, 0, sizeof(*box));
	ask = scroll && window->host.node_scroll_box != NULL ? window->host.node_scroll_box : window->host.node_box;
	if (ask == NULL)
		return 0;

	/* The host's answer; a node without a box leaves it zero. */
	found = ask(window->host.context, &element->node, box);
	if (!found) {
		memset(box, 0, sizeof(*box));
		return 0;
	}

	/* Succeeded: the element has a box. */
	return 1;
}

/*
 * Finds where an element's padding box starts in the viewport, in CSS
 * pixels (the box less the scroll, past the border); reports whether the
 * element has a box.
 */
int
bind_element_padding_origin(
	struct bind_window *window,
	struct dom_element *element,
	double *x,
	double *y)
{
	struct bind_box box;
	double scroll_x;
	double scroll_y;

	/* Nowhere without a box. */
	if (!geometry_box(window, element, &box))
		return 0;

	/* The box in the viewport, inside its border. */
	geometry_scroll(window, &scroll_x, &scroll_y);
	*x = box.x - scroll_x + box.border_left;
	*y = box.y - scroll_y + box.border_top;

	/* Succeeded: the origin. */
	return 1;
}

/*
 * Takes a point of the viewport, in CSS pixels, back through the transforms on an element's box and around it, to where
 * the layout placed what is there (where bind_element_padding_origin measures from).  The point is kept where the host
 * cannot take it back.
 */
void
bind_element_layout_point(
	struct bind_window *window,
	struct dom_element *element,
	double *x,
	double *y)
{
	double scroll_x;
	double scroll_y;
	double point_x;
	double point_y;
	int found;

	/* A host that does not tell transforms keeps the point. */
	if (window->host.node_local_point == NULL)
		return;

	/* The point of the document, and back in the viewport what the host gives. */
	geometry_scroll(window, &scroll_x, &scroll_y);
	point_x = *x + scroll_x;
	point_y = *y + scroll_y;
	found = window->host.node_local_point(window->host.context, &element->node, &point_x, &point_y);
	if (!found)
		return;
	*x = point_x - scroll_x;
	*y = point_y - scroll_y;
}

/*
 * Finds where the layer an element paints in starts on the page, in CSS
 * pixels (the border box of the element itself or of the nearest ancestor
 * that is positioned or makes the containing block of fixed boxes); found
 * says whether there is one.
 */
int
bind_element_layer_origin(
	struct bind_window *window,
	struct dom_element *element,
	int *found,
	double *x,
	double *y)
{
	struct dom_node *walk;
	struct bind_box box;
	int position;
	int error;

	/* The element and then its ancestors. */
	*found = 0;
	for (walk = &element->node; walk != NULL && walk->type == DOM_ELEMENT; walk = dom_flat_parent(walk)) {
		error = geometry_position(window, (struct dom_element *)walk, &position, NULL, NULL);
		if (error != 0)
			return error;
		if (position == CSS_POSITION_STATIC)
			continue;

		/* The first layer with a box. */
		if (geometry_box(window, (struct dom_element *)walk, &box)) {
			*found = 1;
			*x = box.x;
			*y = box.y;
			return 0;
		}
	}

	/* Succeeded: there is no layer, or the layer's place. */
	return 0;
}

/* Tells whether an element is the document's root element (the html element). */
static int
geometry_is_root(
	const struct bind_window *window,
	const struct dom_element *element)
{
	/* The root is the document's child. */
	if (element->node.parent != &window->document->node)
		return 0;

	/* Succeeded: it is the root. */
	return 1;
}

/*
 * Tells whether an element stands for the document's view: whether its scroll place is the document's
 * (GEOMETRY_VIEW_SCROLL) and its client area the viewport (GEOMETRY_VIEW_CLIENT).  That is the root element, and in quirks mode
 * the body, whose scroll is its own when both it and the root are scroll containers (GEOMETRY_VIEW_CLIENT alone); the root of a
 * quirks-mode document never scrolls (GEOMETRY_VIEW_STILL).
 */
static int
geometry_view(
	struct bind_window *window,
	struct dom_element *element)
{
	struct dom_node *root;
	struct dom_node *node;
	int is_root;
	int body;
	int scrolls;

	/* In the other modes, the root alone; in quirks mode the root stays. */
	is_root = geometry_is_root(window, element);
	if (window->document->quirks != DOM_QUIRKS) {
		if (is_root)
			return GEOMETRY_VIEW_CLIENT | GEOMETRY_VIEW_SCROLL;
		return 0;
	}
	if (is_root)
		return GEOMETRY_VIEW_STILL;

	/* The document's body: the first of the root's. */
	root = element->node.parent;
	body = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BODY);
	if (!body || root == NULL || root->parent != &window->document->node)
		return 0;
	for (node = element->node.previous; node != NULL; node = node->previous) {
		body = dom_element_is(node, DOM_NS_HTML, DOM_TAG_BODY);
		if (body)
			return 0;
	}

	/* It scrolls by itself when its overflow does not go to the viewport and makes it a scroll container. */
	scrolls = geometry_scrolls_itself(window, element);
	if (scrolls)
		scrolls = geometry_scrolls_itself(window, (struct dom_element *)root);
	if (scrolls)
		return GEOMETRY_VIEW_CLIENT;

	/* Succeeded: it stands for the view. */
	return GEOMETRY_VIEW_CLIENT | GEOMETRY_VIEW_SCROLL;
}

/* Tells whether an element's overflow, on either axis, is other than visible or clip. */
static int
geometry_scrolls_itself(
	struct bind_window *window,
	struct dom_element *element)
{
	struct css_style *style;
	int across;
	int down;
	int error;

	/* Without memory for the style, or without one, it is taken not to. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return 0;
	error = geometry_style_of(window, element, style);
	across = error == 0 && style->overflow_x != CSS_OVERFLOW_VISIBLE && style->overflow_x != CSS_OVERFLOW_CLIP;
	down = error == 0 && style->overflow_y != CSS_OVERFLOW_VISIBLE && style->overflow_y != CSS_OVERFLOW_CLIP;
	free(style);

	/* Reports whether either axis scrolls. */
	return across || down;
}

/* Puts a number inside a range. */
static void
geometry_clamp(
	double *value,
	double low,
	double high)
{
	if (*value < low)
		*value = low;
	if (*value > high)
		*value = high;
}

/*
 * Scrolls an element's content to a place on the axes given (its scroll container's range: from zero to its scroll size
 * less its client size; a box that does not scroll stays), and has the page laid out again when it moved.  A smooth one
 * (behavior, or the element's scroll-behavior where it names none) moves there by itself: then it returns 1, and adds
 * how far it will go to ahead (two numbers; may be NULL).
 */
static int
geometry_element_scroll(
	struct bind_window *window,
	struct dom_element *element,
	double x,
	int given_x,
	double y,
	int given_y,
	int relative,
	int behavior,
	double *ahead)
{
	struct bind_box box;
	double next_x;
	double next_y;
	double range_x;
	double range_y;
	unsigned axes;
	int smooth;
	int taken;

	/* Only a block that clips its overflow scrolls. */
	if (!geometry_scroll_box(window, element, &box) || !box.block || !box.scrolls)
		return 0;

	/* Whether it moves there by itself. */
	smooth = 0;
	if (behavior == SCROLL_SMOOTH) {
		smooth = 1;
	} else if (behavior == SCROLL_AUTO) {
		smooth = box.scroll_smooth;
	}
	range_x = box.scroll_width - (box.width - box.border_left - box.border_right);
	range_y = box.scroll_height - (box.height - box.border_top - box.border_bottom);
	if (range_x < 0.0)
		range_x = 0.0;
	if (range_y < 0.0)
		range_y = 0.0;
	next_x = element->scroll_x;
	next_y = element->scroll_y;
	if (given_x)
		next_x = geometry_finite(x);
	if (given_y)
		next_y = geometry_finite(y);
	/* The range runs from the scroll origin: nonpositive when the origin is at the right or bottom edge. */
	geometry_clamp(&next_x, box.scroll_flip_x ? -range_x : 0.0, box.scroll_flip_x ? 0.0 : range_x);
	geometry_clamp(&next_y, box.scroll_flip_y ? -range_y : 0.0, box.scroll_flip_y ? 0.0 : range_y);

	/* A scroller that snaps puts the script's place on one of its positions. */
	if (window->host.snap_place != NULL) {
		axes = 0U;
		if (given_x)
			axes |= 1U;
		if (given_y)
			axes |= 2U;
		(void)window->host.snap_place(window->host.context, element, &next_x, &next_y, axes, relative);
	}

	/* A smooth scroll goes there by itself; a scroll made at once stops one under way. */
	if (window->host.scroll_script != NULL) {
		taken = window->host.scroll_script(window->host.context, element, next_x, next_y, smooth);
		if (taken) {
			if (ahead != NULL) {
				ahead[0] += next_x - element->scroll_x;
				ahead[1] += next_y - element->scroll_y;
			}
			return 1;
		}
	}
	if (next_x == element->scroll_x && next_y == element->scroll_y)
		return 0;
	element->scroll_x = next_x;
	element->scroll_y = next_y;
	dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
	(void)bind_note_scroll(&element->node, 0);

	/* Succeeded: it moved at once. */
	return 0;
}

/*
 * Finds the zoom an element is under besides its document's (1 without a box): a scroll position the page gives in the
 * element's own pixels is this many times the document's CSS pixels the element keeps it in.
 */
static double
geometry_element_zoom(
	struct bind_window *window,
	struct dom_element *element)
{
	struct bind_box box;

	if (!geometry_box(window, element, &box) || !(box.zoom > 0.0))
		return 1.0;
	return box.zoom;
}

/*
 * Finds how far the document is scrolled once it is laid out as it now is: a
 * place past the start of the scroll range may be past its end, so the layout
 * is brought up to date first (a page at its top needs none, unless it snaps).
 */
static void
geometry_scroll_current(
	struct bind_window *window,
	double *x,
	double *y)
{
	struct bind_box box;
	struct dom_node *root;
	int seen;

	/* The origin is within any range; a new layout may still move a viewport that snaps away from it. */
	geometry_scroll(window, x, y);
	seen = css_snap_seen();
	if (*x == 0.0 && *y == 0.0 && !seen)
		return;

	/* The root element's box has the page laid out. */
	for (root = window->document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;
	if (root == NULL)
		return;
	(void)geometry_box(window, (struct dom_element *)root, &box);
	geometry_scroll(window, x, y);
}

/* Finds how far the document is scrolled, in CSS pixels (0 when the host does not say). */
static void
geometry_scroll(
	const struct bind_window *window,
	double *x,
	double *y)
{
	/* Nothing until the host says. */
	*x = 0.0;
	*y = 0.0;

	/* A frame's document keeps its own; the page's is the host's. */
	if (window->frame != NULL && window->document != NULL) {
		*x = window->document->scroll_x;
		*y = window->document->scroll_y;
		return;
	}
	if (window->host.scroll != NULL)
		window->host.scroll(window->host.context, x, y);
}

/* Finds how far the window's document is scrolled (geometry_scroll, for the rest of the binding). */
void
bind_window_scroll(
	const struct bind_window *window,
	double *x,
	double *y)
{
	geometry_scroll(window, x, y);
}

/* Scrolls the window's document to a place (geometry_scroll_move, for the rest of the binding). */
void
bind_window_scroll_move(
	struct bind_window *window,
	double x,
	double y)
{
	(void)geometry_scroll_move(window, x, y, 0U, 0, SCROLL_AUTO);
}

/* Rounds a measure to whole pixels, halves up. */
static double
geometry_round(
	double value)
{
	/* The nearest whole number. */
	return floor(value + 0.5);
}

/* Makes a DOMRect with a place and a size. */
static int
geometry_rect_create(
	struct bind_window *window,
	double x,
	double y,
	double width,
	double height,
	vm_value *value)
{
	double numbers[4];
	int status;

	/* A DOMRect of the numbers with the window's prototype. */
	numbers[0] = x;
	numbers[1] = y;
	numbers[2] = width;
	numbers[3] = height;
	status = geometry_rect_make(window, window->prototypes[BIND_DOM_RECT], numbers, 1, value);
	if (status != 0)
		return status;

	/* Succeeded: the rectangle. */
	return 0;
}

/* Makes a rectangle's object of a prototype from its x, y, width and height, a DOMRect's when is_mutable is set. */
static int
geometry_rect_make(
	struct bind_window *window,
	struct vm_object *prototype,
	const double *numbers,
	int is_mutable,
	vm_value *value)
{
	struct geometry_rect *rect;
	struct vm_object *object;

	/* The state. */
	rect = vm_heap_alloc(window->realm->heap, &geometry_rect_type, sizeof(*rect));
	if (rect == NULL)
		return ENOMEM;
	rect->x = numbers[0];
	rect->y = numbers[1];
	rect->width = numbers[2];
	rect->height = numbers[3];
	rect->is_mutable = is_mutable;

	/* The object with the prototype. */
	object = vm_object_create(window->realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(rect);

	/* Succeeded: the rectangle. */
	*value = vm_value_cell(object);
	return 0;
}

/* Makes a DOMRect with a place and a size, for the other parts of the binding. */
int
bind_rect_create(
	struct bind_window *window,
	double x,
	double y,
	double width,
	double height,
	vm_value *value)
{
	int status;

	/* The same object a DOMRect's getBoundingClientRect gives. */
	status = geometry_rect_create(window, x, y, width, height, value);
	if (status != 0)
		return status;

	/* Succeeded: the rectangle. */
	return 0;
}

/*
 * Reads the mutability and coordinates of a DOMRect or DOMRectReadOnly
 * directly from its native state without running script.
 *
 * Returns 1 when value is a DOMRect or DOMRectReadOnly, or 0 otherwise.
 */
int
bind_dom_rect_info(
	vm_value value,
	int *is_mutable,
	double coords[4])
{
	const struct vm_object *object;
	const struct vm_cell *cell;
	const struct geometry_rect *rect;
	int is_object;
	int is_cell;

	/* Only a platform object carries rectangle state. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return 0;

	/* Its internal value must be a geometry_rect cell. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return 0;
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &geometry_rect_type)
		return 0;

	/* Copies the fields requested by the caller. */
	rect = (const struct geometry_rect *)cell;
	if (is_mutable != NULL)
		*is_mutable = rect->is_mutable;
	if (coords != NULL) {
		coords[0] = rect->x;
		coords[1] = rect->y;
		coords[2] = rect->width;
		coords[3] = rect->height;
	}

	/* Succeeded: value is a DOMRect or DOMRectReadOnly. */
	return 1;
}

/*
 * Makes a DOMRectReadOnly with a place and a size for structured cloning.
 */
int
bind_rect_readonly_create(
	struct bind_window *window,
	double x,
	double y,
	double width,
	double height,
	vm_value *value)
{
	struct vm_object *prototype;
	double numbers[4];
	uint32_t number;
	int status;

	/* Looks up the DOMRectReadOnly prototype from the surface table. */
	status = bind_surface_number("DOMRectReadOnly", &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(window, number, &prototype);
	if (status != 0)
		return status;

	/* Allocates an immutable rectangle wrapper with the given coordinates. */
	numbers[0] = x;
	numbers[1] = y;
	numbers[2] = width;
	numbers[3] = height;
	status = geometry_rect_make(window, prototype, numbers, 0, value);
	if (status != 0)
		return status;

	/* Succeeded: the read-only rectangle is ready. */
	return 0;
}

/* Finds the state of the DOMRect a value is, throwing a TypeError otherwise. */
static int
geometry_rect_of(
	struct vm_realm *realm,
	vm_value value,
	struct geometry_rect **rect)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A platform object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Whose cell is a rectangle's state. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A cell of a rectangle's type. */
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &geometry_rect_type) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the state. */
	*rect = (struct geometry_rect *)cell;
	return 0;
}

/* Makes a DOMRect from new DOMRect(x, y, width, height), each 0 when not given. */
static int
geometry_rect_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A rectangle a script may change. */
	window = bind_window_of(realm);
	status = geometry_rect_new(realm, window->prototypes[BIND_DOM_RECT], args, count, 1, result);
	if (status != 0)
		return status;
	return 0;
}

/* Makes a DOMRectReadOnly from new DOMRectReadOnly(x, y, width, height), each 0 when not given. */
int
bind_dom_rect_readonly_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	uint32_t number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The interface's prototype, which the table made. */
	window = bind_window_of(realm);
	status = bind_surface_number("DOMRectReadOnly", &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(window, number, &prototype);
	if (status != 0)
		return status;

	/* A rectangle nothing changes. */
	status = geometry_rect_new(realm, prototype, args, count, 0, result);
	if (status != 0)
		return status;
	return 0;
}

/* Makes the rectangle of a constructor's arguments, with the prototype of new.target (a subclass's) or else fallback. */
static int
geometry_rect_new(
	struct vm_realm *realm,
	struct vm_object *fallback,
	const vm_value *args,
	unsigned count,
	int is_mutable,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	double numbers[4];
	unsigned index;
	vm_value fallback_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	fallback_value = vm_value_cell(fallback);
	vm_pin_argument(realm->heap, &fallback_value);

	/* Each of the four numbers, an argument left out or undefined being 0. */
	window = bind_window_of(realm);
	for (index = 0; index < 4U; index++) {
		numbers[index] = 0.0;
		if (index >= count || args[index] == VM_VALUE_UNDEFINED)
			continue;

		/* The argument as a number. */
		status = vm_to_number(realm, args[index], &numbers[index]);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The prototype a class that extends the interface gives. */
	status = vm_construct_prototype(realm, realm->new_target, vm_object_of(fallback_value), &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the rectangle. */
	status = geometry_rect_make(window, prototype, numbers, is_mutable, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads a DOMRectInit dictionary's x, y, width and height into numbers; a
 * member left out, or no dictionary, is 0.  type_error is the message of a
 * value that is no dictionary.
 */
static int
geometry_rect_init(
	struct vm_realm *realm,
	vm_value init,
	const char *type_error,
	double *numbers)
{
	/* The members in the order WebIDL reads them, and where each goes. */
	static const char *const names[4] = { "height", "width", "x", "y" };
	static const unsigned places[4] = { 3U, 2U, 0U, 1U };
	vm_value value;
	unsigned index;
	int present;
	size_t mark;
	int status;

	/* Nothing given: a rectangle of zeros. */
	for (index = 0; index < 4U; index++)
		numbers[index] = 0.0;
	if (init == VM_VALUE_UNDEFINED || init == VM_VALUE_NULL)
		return 0;

	/* A dictionary is an object. */
	if (!vm_value_is_object(init))
		return vm_throw_type_error(realm, type_error);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* Each member that is there. */
	for (index = 0; index < 4U; index++) {
		status = bind_get_option(realm, init, names[index], &present, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (!present || value == VM_VALUE_UNDEFINED)
			continue;
		status = vm_to_number(realm, value, &numbers[places[index]]);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the numbers are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a DOMRect from a DOMRectInit (DOMRect.fromRect). */
static int
geometry_rect_from_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double numbers[4];
	int status;

	UNUSED_PARAMETER(this_value);

	/* The dictionary's numbers. */
	window = bind_window_of(realm);
	status = geometry_rect_init(realm, js_argument(args, count, 0),
	    "Failed to execute 'fromRect' on 'DOMRect': The provided value is not of type 'DOMRectInit'.", numbers);
	if (status != 0)
		return status;

	/* Succeeded: the rectangle. */
	status = geometry_rect_make(window, window->prototypes[BIND_DOM_RECT], numbers, 1, result);
	if (status != 0)
		return status;
	return 0;
}

/* Makes a DOMRectReadOnly from a DOMRectInit (DOMRectReadOnly.fromRect). */
int
bind_dom_rect_readonly_from_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	double numbers[4];
	uint32_t number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The dictionary's numbers. */
	window = bind_window_of(realm);
	status = geometry_rect_init(realm, js_argument(args, count, 0),
	    "Failed to execute 'fromRect' on 'DOMRectReadOnly': The provided value is not of type 'DOMRectInit'.", numbers);
	if (status != 0)
		return status;

	/* The interface's prototype. */
	status = bind_surface_number("DOMRectReadOnly", &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(window, number, &prototype);
	if (status != 0)
		return status;

	/* Succeeded: the rectangle. */
	status = geometry_rect_make(window, prototype, numbers, 0, result);
	if (status != 0)
		return status;
	return 0;
}

/* Reports the part of a DOMRect the getter knows (x, y, width or height of a DOMRect's own). */
static int
geometry_rect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct geometry_rect *rect;
	struct vm_function *callee;
	int part;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The rectangle, which must be a DOMRect, and the part. */
	status = geometry_rect_of(realm, this_value, &rect);
	if (status != 0)
		return status;
	if (!rect->is_mutable)
		return bind_throw_illegal(realm);
	callee = js_builtin_callee(realm);
	part = vm_value_as_int32(callee->data);

	/* Succeeded: the part's number. */
	*result = vm_value_number(geometry_rect_value(rect, part));
	return 0;
}

/* Reports the part of a rectangle a getter of DOMRectReadOnly is named for. */
int
bind_dom_rect_readonly_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct geometry_rect *rect;
	uint32_t number;
	uint32_t index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The rectangle. */
	status = geometry_rect_of(realm, this_value, &rect);
	if (status != 0)
		return status;

	/*
	 * The member of the table the function was made for: the interface's
	 * first members are those of geometry_rect_members in their order
	 * (bind_geometry_inherit checks it).
	 */
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;
	if (index >= GEOMETRY_RECT_PARTS)
		return EINVAL;

	/* Succeeded: the part's number. */
	*result = vm_value_number(geometry_rect_value(rect, geometry_rect_members[index].part));
	return 0;
}

/* Sets the place or the size of a DOMRect (x, y, width and height). */
static int
geometry_rect_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct geometry_rect *rect;
	struct vm_function *callee;
	double number;
	int part;
	int status;

	/* The rectangle, which must be a DOMRect, the part and the number. */
	*result = VM_VALUE_UNDEFINED;
	status = geometry_rect_of(realm, this_value, &rect);
	if (status != 0)
		return status;
	if (!rect->is_mutable)
		return bind_throw_illegal(realm);
	callee = js_builtin_callee(realm);
	part = vm_value_as_int32(callee->data);
	status = vm_to_number(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;

	/* Chooses the field the part is. */
	switch (part) {
	case GEOMETRY_RECT_X:
		rect->x = number;
		break;
	case GEOMETRY_RECT_Y:
		rect->y = number;
		break;
	case GEOMETRY_RECT_WIDTH:
		rect->width = number;
		break;
	default:
		rect->height = number;
		break;
	}

	/* Succeeded: the rectangle is changed. */
	return 0;
}

/* Makes a plain object of a rectangle's eight numbers (toJSON). */
int
bind_dom_rect_to_json(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct geometry_rect_member *member;
	struct geometry_rect *rect;
	vm_value object;
	double number;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* The rectangle and a plain object. */
	status = geometry_rect_of(realm, this_value, &rect);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Each member, as a data property. */
	for (member = geometry_rect_members; member->name != NULL; member++) {
		number = geometry_rect_value(rect, member->part);
		status = js_builtin_value(realm, vm_object_of(object), member->name, vm_value_number(number), VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the object. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports one part of a rectangle: its place, its size or one of its edges. */
static double
geometry_rect_value(
	const struct geometry_rect *rect,
	int part)
{
	/* Chooses the part. */
	switch (part) {
	case GEOMETRY_RECT_X:
		return rect->x;
	case GEOMETRY_RECT_Y:
		return rect->y;
	case GEOMETRY_RECT_WIDTH:
		return rect->width;
	case GEOMETRY_RECT_HEIGHT:
		return rect->height;
	case GEOMETRY_RECT_TOP:
		return geometry_nan_min(rect->y, rect->y + rect->height);
	case GEOMETRY_RECT_RIGHT:
		return geometry_nan_max(rect->x, rect->x + rect->width);
	case GEOMETRY_RECT_BOTTOM:
		return geometry_nan_max(rect->y, rect->y + rect->height);
	default:
		break;
	}

	/* The left edge. */
	return geometry_nan_min(rect->x, rect->x + rect->width);
}

/* The smaller of two edges, NaN when either is (the Geometry Interfaces' minimum, unlike fmin's). */
static double
geometry_nan_min(
	double left,
	double right)
{
	/* A NaN makes the result one. */
	if (isnan(left) || isnan(right))
		return NAN;
	return fmin(left, right);
}

/* The larger of two edges, NaN when either is. */
static double
geometry_nan_max(
	double left,
	double right)
{
	/* A NaN makes the result one. */
	if (isnan(left) || isnan(right))
		return NAN;
	return fmax(left, right);
}

/* Computes an element's style: by the host, or for a frame's document by its own cascade (ENOENT when neither can). */
static int
geometry_style_of(
	struct bind_window *window,
	struct dom_element *element,
	struct css_style *style)
{
	if (window->host.computed_style != NULL)
		return window->host.computed_style(window->host.context, element, style);
	if (!window->owned || window->context_depth == 0 || window->detached)
		return ENOENT;
	return bind_style_context_compute(window, element, style);
}

/*
 * Finds an element's computed position (static when the host cannot say:
 * an element outside the document), as positioned when the layout makes
 * it a containing block.  Unless NULL, declared is its position property
 * as computed, and contents tells whether it has no box of its own
 * (display: contents).
 */
static int
geometry_position(
	struct bind_window *window,
	struct dom_element *element,
	int *position,
	int *declared,
	int *contents)
{
	struct css_style *style;
	struct bind_box box;
	int error;

	/* Static until the host says. */
	*position = CSS_POSITION_STATIC;
	if (declared != NULL)
		*declared = CSS_POSITION_STATIC;
	if (contents != NULL)
		*contents = 0;

	/* The element's style (on the heap: it is large). */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = geometry_style_of(window, element, style);
	if (error == 0) {
		*position = style->position;
		if (declared != NULL)
			*declared = style->position;
		if (contents != NULL)
			*contents = style->display == CSS_DISPLAY_CONTENTS;

		/* An element the layout makes the containing block of fixed boxes (a transform, a filter, containment) is as good as positioned here. */
		if (*position == CSS_POSITION_STATIC && css_style_contains_fixed(style, geometry_is_root(window, element), 1) && geometry_box(window, element, &box) && box.contains_fixed)
			*position = CSS_POSITION_RELATIVE;

		/* So is one whose will-change names position, which the layout makes the containing block of absolute boxes. */
		if (*position == CSS_POSITION_STATIC && (style->will_change_contains & CSS_WILL_CHANGE_ABSOLUTE) != 0 &&
		    geometry_box(window, element, &box) && box.contains_absolute)
			*position = CSS_POSITION_RELATIVE;
	}
	free(style);

	/* An element outside the document is static. */
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the position. */
	return 0;
}

/* Tells whether the layout makes an element the containing block of the fixed boxes inside it. */
static int
geometry_fixed_container(
	struct bind_window *window,
	struct dom_element *element,
	int *contains)
{
	struct css_style *style;
	struct bind_box box;
	int error;

	*contains = 0;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = geometry_style_of(window, element, style);
	if (error == 0)
		*contains = css_style_contains_fixed(style, geometry_is_root(window, element), 1) && geometry_box(window, element, &box) && box.contains_fixed;
	free(style);
	if (error == ENOENT)
		return 0;
	return error;
}

/* Tells whether an ancestor's box is under another whole zoom than zoom (an ancestor without a box, or a zoom not known, is not). */
static int
geometry_zoom_differs(
	struct bind_window *window,
	struct dom_element *ancestor,
	double zoom)
{
	struct bind_box box;
	int found;

	if (zoom <= 0.0)
		return 0;
	found = geometry_box(window, ancestor, &box);
	if (!found || box.device_zoom <= 0.0)
		return 0;
	return box.device_zoom != zoom;
}

/*
 * Finds an element's offset parent (CSSOM View): none for the root, the
 * body, an element without a box or a fixed one; otherwise its nearest
 * ancestor with a box of its own that is positioned, the body, or, when
 * the element's own position is static, a td, th or table element.  As
 * in the other engines (an extension of WebKit, not
 * in CSSOM View), the search also stops at the nearest ancestor whose box
 * is under another zoom than the element's, a fixed element's included.
 */
static int
geometry_offset_parent(
	struct bind_window *window,
	struct dom_element *element,
	struct dom_element **parent)
{
	struct dom_element *ancestor;
	struct dom_node *walk;
	struct bind_box box;
	int position;
	int declared;
	int contents;
	int found;
	int root;
	int body;
	int stops;
	int error;

	/* The root and the body have none. */
	*parent = NULL;
	root = geometry_is_root(window, element);
	if (root)
		return 0;
	body = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BODY);
	if (body)
		return 0;

	/* Nor does an element without a box, or one in the top layer. */
	found = geometry_box(window, element, &box);
	if (!found || element->popover_open != 0)
		return 0;

	/* Nor a fixed one. */
	error = geometry_position(window, element, &position, &declared, NULL);
	if (error != 0)
		return error;
	if (position == CSS_POSITION_FIXED) {
		/* Unless an ancestor the layout makes the containing block of fixed boxes holds what is fixed inside it. */
		for (walk = dom_flat_parent(&element->node); walk != NULL && walk->type == DOM_ELEMENT; walk = dom_flat_parent(walk)) {
			ancestor = (struct dom_element *)walk;

			/* Or one under another zoom comes first. */
			if (geometry_zoom_differs(window, ancestor, box.device_zoom)) {
				*parent = ancestor;
				return 0;
			}
			error = geometry_fixed_container(window, ancestor, &stops);
			if (error != 0)
				return error;
			if (stops) {
				*parent = ancestor;
				return 0;
			}

			/* None above one in the top layer holds it. */
			if (ancestor->popover_open != 0)
				return 0;
		}
		return 0;
	}

	/* The nearest ancestor that is one. */
	for (walk = dom_flat_parent(&element->node); walk != NULL && walk->type == DOM_ELEMENT; walk = dom_flat_parent(walk)) {
		ancestor = (struct dom_element *)walk;
		error = geometry_position(window, ancestor, &position, NULL, &contents);
		if (error != 0)
			return error;

		/* Not one without a box of its own: the other engines walk the boxes. */
		if (contents)
			continue;

		/* A positioned one. */
		if (position != CSS_POSITION_STATIC) {
			*parent = ancestor;
			return 0;
		}

		/* The body. */
		body = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_BODY);
		if (body) {
			*parent = ancestor;
			return 0;
		}

		/* A table cell or a table, for an element whose own position is static (not one positioned by what makes it a containing block). */
		stops = declared == CSS_POSITION_STATIC && geometry_stops_offset(walk);
		if (stops) {
			*parent = ancestor;
			return 0;
		}

		/* One under another zoom. */
		if (geometry_zoom_differs(window, ancestor, box.device_zoom)) {
			*parent = ancestor;
			return 0;
		}
	}

	/* None. */
	return 0;
}

/*
 * Reports how far an element's border box is from its offset parent's
 * padding box (from the document's origin when the parent is none or the
 * body), down or across, in whole pixels.
 */
static int
geometry_offset(
	struct vm_realm *realm,
	vm_value this_value,
	int top,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *parent;
	struct dom_element *root;
	struct bind_box parent_box;
	struct bind_box box;
	double scroll_x;
	double scroll_y;
	double value;
	int body;
	int position;
	int found;
	int status;

	/* The element and its box; without one or for the HTML body element it is 0. */
	window = bind_window_of(realm);
	status = geometry_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	body = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BODY);
	if (body) {
		*result = vm_value_int32(0);
		return 0;
	}
	found = geometry_box(window, element, &box);
	if (!found) {
		*result = vm_value_int32(0);
		return 0;
	}

	/* The offset parent. */
	status = geometry_offset_parent(window, element, &parent);
	if (status != 0)
		return status;

	/* From the document's origin, or from the parent's padding box, where the layout places them (the transforms left out; an inline box from its first line). */
	value = box.offset.x - box.moved_x;
	if (top)
		value = box.offset.y - box.moved_y;
	body = 0;
	position = CSS_POSITION_STATIC;
	if (parent != NULL) {
		body = dom_element_is(&parent->node, DOM_NS_HTML, DOM_TAG_BODY);
		if (body) {
			int ignored;

			status = geometry_position(window, parent, &ignored, &position, NULL);
			if (status != 0)
				return status;
		}
	}
	if (parent != NULL && !body) {
		geometry_box(window, parent, &parent_box);
		if (top) {
			value -= parent_box.offset.y - parent_box.moved_y + parent_box.border_top;
		} else {
			value -= parent_box.offset.x - parent_box.moved_x + parent_box.border_left;
		}
	} else if (parent != NULL && body && position != CSS_POSITION_STATIC) {
		/* A positioned body offsetParent measures from body's border box (without subtracting body's border). */
		geometry_box(window, parent, &parent_box);
		if (top)
			value -= parent_box.offset.y - parent_box.moved_y;
		else
			value -= parent_box.offset.x - parent_box.moved_x;
	} else if (parent != NULL && body) {
		/* A static body offsetParent measures from the document element's border box, unless an absolute child bypasses both body and html. */
		struct dom_node *walk;
		int el_pos;
		int el_declared;
		int root_pos;
		int subtract_root;

		root = NULL;
		for (walk = element->node.document->node.first_child; walk != NULL; walk = walk->next) {
			if (walk->type == DOM_ELEMENT) {
				root = (struct dom_element *)walk;
				break;
			}
		}
		subtract_root = 1;
		status = geometry_position(window, element, &el_pos, &el_declared, NULL);
		if (status != 0)
			return status;
		if (el_declared == CSS_POSITION_ABSOLUTE) {
			root_pos = CSS_POSITION_STATIC;
			if (root != NULL) {
				status = geometry_position(window, root, &root_pos, NULL, NULL);
				if (status != 0)
					return status;
			}
			if (root_pos == CSS_POSITION_STATIC)
				subtract_root = 0;
		}
		if (subtract_root && root != NULL && geometry_box(window, root, &parent_box)) {
			if (top)
				value -= parent_box.offset.y - parent_box.moved_y;
			else
				value -= parent_box.offset.x - parent_box.moved_x;
		}
	}

	/* A box fixed to the viewport is measured from the viewport, which the document's scroll has moved. */
	if (parent == NULL && box.viewport_fixed) {
		geometry_scroll(window, &scroll_x, &scroll_y);
		value -= top ? scroll_y : scroll_x;
	}

	/* A zoomed element reports the distance in its own pixels. */
	if (box.zoom > 0.0 && box.zoom != 1.0)
		value /= box.zoom;

	/* Succeeded: in whole pixels. */
	*result = vm_value_number(geometry_round(value));
	return 0;
}

/* Reads the behavior of a scroll's options (SCROLL_*): "auto", the default, "smooth" or "instant"; another value is a TypeError. */
static int
geometry_scroll_behavior(
	struct vm_realm *realm,
	vm_value options,
	int *behavior)
{
	struct vm_string *text;
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	*behavior = SCROLL_AUTO;
	status = bind_get_option(realm, options, "behavior", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);
	status = bind_to_string(realm, value, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (vm_string_equal_ascii(text, "smooth")) {
		*behavior = SCROLL_SMOOTH;
	} else if (vm_string_equal_ascii(text, "instant")) {
		*behavior = SCROLL_INSTANT;
	} else if (!vm_string_equal_ascii(text, "auto")) {
		status = vm_throw_type_error(realm, "behavior is not \"auto\", \"instant\" or \"smooth\"");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the behavior is read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads the arguments of the scroll methods: a dictionary with left and
 * top, or two numbers (across, down); says which were given.
 */
static int
geometry_scroll_arguments(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	double *x,
	double *y,
	int *given_x,
	int *given_y,
	int *behavior)
{
	vm_value first;
	vm_value value;
	int is_object;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &first);
	vm_pin_local(realm->heap, &value);

	/* Nothing given yet. */
	*x = 0.0;
	*y = 0.0;
	*given_x = 0;
	*given_y = 0;
	*behavior = SCROLL_AUTO;
	first = js_argument(args, count, 0);

	/* A dictionary's behavior, then its left and top. */
	is_object = vm_value_is_object(first);
	if (is_object || count == 0 || first == VM_VALUE_UNDEFINED) {
		status = geometry_scroll_behavior(realm, first, behavior);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = bind_get_option(realm, first, "left", &present, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (present) {
			status = vm_to_number(realm, value, x);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			*given_x = 1;
		}

		/* Then its top. */
		status = bind_get_option(realm, first, "top", &present, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (present) {
			status = vm_to_number(realm, value, y);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			*given_y = 1;
		}

		/* The coordinates as numbers that are finite. */
		*x = geometry_finite(*x);
		*y = geometry_finite(*y);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Two numbers. */
	status = vm_to_number(realm, first, x);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_to_number(realm, js_argument(args, count, 1), y);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: both, as numbers that are finite. */
	*x = geometry_finite(*x);
	*y = geometry_finite(*y);
	*given_x = 1;
	*given_y = 1;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Asks the host to scroll the document to a place (it keeps the place inside the document).  The axes the script gave
 * (1 across, 2 down; relative: the place is a distance from where the scroll is) go to a snap position of the
 * viewport first when it snaps.  A smooth one of the page's own document (behavior, or the root element's
 * scroll-behavior where it names none) moves there by itself where the host can: then it returns 1.
 */
static int
geometry_scroll_move(
	struct bind_window *window,
	double x,
	double y,
	unsigned axes,
	int relative,
	int behavior)
{
	struct dom_node *root;
	struct bind_box held;
	int seen;
	int smooth;
	int found;
	int taken;

	/* The root element, whose snapping and scroll-behavior the viewport takes. */
	root = NULL;
	if (window->document != NULL) {
		for (root = window->document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
			continue;
	}

	/* A document whose root element snaps its viewport. */
	seen = css_snap_seen();
	if (seen && axes != 0U && window->host.snap_place != NULL && root != NULL)
		(void)window->host.snap_place(window->host.context, (struct dom_element *)root, &x, &y, axes, relative);

	/* A frame's document, which the host keeps inside it. */
	if (window->frame != NULL) {
		if (window->host.child_scroll_to != NULL)
			window->host.child_scroll_to(window->host.context, window, x, y);
		return 0;
	}

	/* A scroll that names no behavior takes the root element's (not the body's), when it has a box. */
	smooth = 0;
	if (behavior == SCROLL_SMOOTH) {
		smooth = 1;
	} else if (behavior == SCROLL_AUTO && root != NULL) {
		found = geometry_box(window, (struct dom_element *)root, &held);
		if (found)
			smooth = held.scroll_smooth;
	}

	/* A smooth scroll moves there by itself where the host takes it. */
	if (smooth && window->host.scroll_smooth != NULL) {
		taken = window->host.scroll_smooth(window->host.context, x, y);
		if (taken)
			return 1;
	}

	/* Nothing without a host that scrolls. */
	if (window->host.scroll_to == NULL)
		return 0;

	/* The host's scroll. */
	window->host.scroll_to(window->host.context, x, y);

	/* Succeeded: it is there at once. */
	return 0;
}

/* Makes a number that is not finite 0, as the scroll methods take them. */
static double
geometry_finite(
	double value)
{
	/* NaN and the infinities are 0. */
	if (value != value)
		return 0.0;
	if (value > 1e300 || value < -1e300)
		return 0.0;

	/* Succeeded: the number. */
	return value;
}

/* Tells whether a static ancestor is the offset parent of an element of static position: a td, a th or a table element. */
static int
geometry_stops_offset(
	const struct dom_node *node)
{
	static const int tags[] = { DOM_TAG_TD, DOM_TAG_TH, DOM_TAG_TABLE };
	size_t index;
	int is;

	/* Each of the elements. */
	for (index = 0; index < sizeof(tags) / sizeof(tags[0]); index++) {
		is = dom_element_is(node, DOM_NS_HTML, tags[index]);
		if (is)
			return 1;
	}

	/* Any other element is not. */
	return 0;
}

/* Finds a scroll event of a kind at a target in the window's list (its index), or reports none. */
static int
geometry_scroll_find(
	const struct bind_window *window,
	const struct dom_node *target,
	int kind,
	size_t *index)
{
	const struct bind_scroll_pending *item;
	size_t at;

	for (at = 0; at < window->scroll_pending.count; at++) {
		item = wb_vector_at(&window->scroll_pending, at);
		if (item->target == target && item->kind == kind) {
			*index = at;
			return 1;
		}
	}
	return 0;
}

/* Takes the scroll event at an index off the list, the later ones moved down. */
static void
geometry_scroll_remove(
	struct bind_window *window,
	size_t index)
{
	struct bind_scroll_pending *items;

	items = window->scroll_pending.items;
	memmove(&items[index], &items[index + 1U], (window->scroll_pending.count - index - 1U) * sizeof(items[0]));
	window->scroll_pending.count--;
}

/* Adds a scroll event of a kind at a target unless it waits already. */
static int
geometry_scroll_add(
	struct bind_window *window,
	struct dom_node *target,
	int kind)
{
	struct bind_scroll_pending item;
	size_t index;
	int status;

	if (geometry_scroll_find(window, target, kind, &index))
		return 0;
	item.target = target;
	item.kind = kind;
	item.snaps = 0;
	status = wb_vector_push(&window->scroll_pending, &item);
	if (status != 0)
		return status;

	/* Succeeded: the event waits. */
	return 0;
}

/* Tells whether an attribute of an element has a name (ASCII). */
static int
geometry_has_attribute(
	const struct dom_element *element,
	const char *name)
{
	size_t index;

	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].ns == DOM_NS_NONE && vm_string_equal_ascii(element->attributes[index].name, name))
			return 1;
	}
	return 0;
}

/*
 * Tells whether anything may hear a scroll event at a target: a listener or handler of scroll or scrollend
 * was added in the window, or a handler content attribute the parser set stands for one (the element's own;
 * for the document, the onscroll of the body or frameset, which is the window's, and a body's or frameset's
 * own onscroll is not its own but the window's).
 */
static int
geometry_scroll_wanted(
	const struct bind_window *window,
	const struct dom_node *target)
{
	const struct dom_node *root;
	const struct dom_node *body;
	const struct dom_element *element;

	if (window->scroll_watched)
		return 1;
	if (target->type == DOM_ELEMENT) {
		element = (const struct dom_element *)target;
		if (element->ns != DOM_NS_HTML && element->ns != DOM_NS_SVG && element->ns != DOM_NS_MATHML)
			return 0;
		if (dom_element_is(target, DOM_NS_HTML, DOM_TAG_BODY) || dom_element_is(target, DOM_NS_HTML, DOM_TAG_FRAMESET))
			return geometry_has_attribute(element, "onscrollend");
		return geometry_has_attribute(element, "onscroll") || geometry_has_attribute(element, "onscrollend");
	}

	/* The document: the window's handler, from the first body or frameset of the root element. */
	for (root = window->document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;
	if (root == NULL || !dom_element_is(root, DOM_NS_HTML, DOM_TAG_HTML))
		return 0;
	for (body = root->first_child; body != NULL; body = body->next) {
		if (dom_element_is(body, DOM_NS_HTML, DOM_TAG_BODY) || dom_element_is(body, DOM_NS_HTML, DOM_TAG_FRAMESET))
			return geometry_has_attribute((const struct dom_element *)body, "onscroll");
	}
	return 0;
}

/*
 * Notes that a document's viewport (the document node) or an element was scrolled: its scroll event waits
 * for the next rendering update, with its scrollend (a script's scroll is done at once; the user's when no
 * scroll of the user's followed for a while).  The update is asked for only when something may hear them.
 * The callers ignore a failure for memory: that scroll's events are lost, nothing else.
 */
int
bind_note_scroll(
	struct dom_node *target,
	int user)
{
	struct bind_window *window;
	struct bind_window *up;
	size_t index;
	int depth;
	int status;

	window = target->document != NULL ? target->document->view : NULL;
	if (target->type == DOM_DOCUMENT)
		window = ((struct dom_document *)target)->view;
	if (window == NULL || window->detached || window->document == NULL)
		return 0;

	/* The animations that only turn and were all out of sight may come into it: they are asked to take their step again. */
	if (window->turns_unseen) {
		window->turns_unseen = 0;
		(void)bind_animation_sync(window, 5, NULL, NULL, 0.0, 0.0, 0.0, 0U);
	}
	status = geometry_scroll_add(window, target, BIND_SCROLL_EVENT);
	if (status == 0 && (!user || user == 3)) {
		if (geometry_scroll_find(window, target, BIND_SCROLL_SETTLING, &index))
			geometry_scroll_remove(window, index);
		if (!user)
			status = geometry_scroll_add(window, target, BIND_SCROLL_END);
	}
	if (status == 0 && (user == 1 || user == 2)) {
		status = geometry_scroll_add(window, target, BIND_SCROLL_SETTLING);
		window->scroll_settle_due = window->now + GEOMETRY_SCROLL_SETTLE_MS;
		if (status == 0 && user == 2 && geometry_scroll_find(window, target, BIND_SCROLL_SETTLING, &index)) {
			((struct bind_scroll_pending *)wb_vector_at(&window->scroll_pending, index))->snaps = 1;
			window->scroll_snap_due = window->now + GEOMETRY_SNAP_SETTLE_MS;
		}
	}
	if (status != 0)
		return status;
	(void)bind_intersection_note(window);

	/* The observers above whose root is this document, and below it with the implicit root, measure again. */
	for (up = bind_window_frame_parent(window), depth = 0; up != NULL && depth < 64; up = bind_window_frame_parent(up), depth++)
		(void)bind_intersection_frame_note(up, BIND_WATCH_FOREIGN);
	if (window->host.frames_note != NULL)
		window->host.frames_note(window->host.context, window, BIND_FRAMES_SCROLLED);
	/* A scroll timeline moves with any scroll. */
	if (window->timelines == 0U && !geometry_scroll_wanted(window, target))
		return 0;
	status = bind_rendering_request_prompt(window);
	if (status != 0)
		return status;

	/* Succeeded: the events wait, and the next update fires them. */
	return 0;
}

/*
 * Notes that the page moved a document's or an element's scroll itself, to keep the content it shows in its place or
 * within what it scrolls over.  Its scrollend is due at once, unless a scroll of the user's has not settled yet: that
 * one goes on, and has the one scrollend of both.
 */
int
bind_note_scroll_kept(
	struct dom_node *target)
{
	const struct bind_window *window;
	size_t index;
	int user;

	/* Tells whether the user's scroll is under way. */
	window = target->document != NULL ? target->document->view : NULL;
	if (target->type == DOM_DOCUMENT)
		window = ((const struct dom_document *)target)->view;
	user = window != NULL && geometry_scroll_find(window, target, BIND_SCROLL_SETTLING, &index);

	/* Noted as a part of that scroll, or as one of its own. */
	return bind_note_scroll(target, user);
}

/* A scroll of an element or of a document that moves by itself starts: a rendering update takes its steps, and its last one brings the scrollend. */
void
bind_scroll_motion_begin(
	struct dom_node *target)
{
	struct bind_window *window;
	size_t index;
	int settling;

	window = target->document != NULL ? target->document->view : NULL;
	if (target->type == DOM_DOCUMENT)
		window = ((struct dom_document *)target)->view;
	if (window == NULL || window->detached)
		return;

	/* A scroll of the person's that waits to settle has its scrollend from the motion instead. */
	settling = geometry_scroll_find(window, target, BIND_SCROLL_SETTLING, &index);
	if (settling)
		geometry_scroll_remove(window, index);
	window->scroll_motion_wanted = 1;
	(void)bind_rendering_request(window);
}

/* The person's input on a scroller that snaps was held where it is: the wait for it to settle starts again. */
void
bind_note_scroll_held(
	struct dom_node *target)
{
	struct bind_window *window;
	size_t index;
	int settling;

	/* Only a scroll that is settling. */
	window = target->document != NULL ? target->document->view : NULL;
	if (window == NULL || window->detached)
		return;
	settling = geometry_scroll_find(window, target, BIND_SCROLL_SETTLING, &index);
	if (settling) {
		window->scroll_settle_due = window->now + GEOMETRY_SCROLL_SETTLE_MS;
		window->scroll_snap_due = window->now + GEOMETRY_SNAP_SETTLE_MS;
	}
}

/* The user's scrolls that settled get their scrollend in the next rendering update. */
int
bind_scroll_settle(
	struct bind_window *window)
{
	struct bind_scroll_pending *item;
	struct dom_node *target;
	size_t index;
	size_t other;
	int moved;
	int status;

	if (window->scroll_settle_due > window->now)
		return 0;
	moved = 0;
	index = 0;
	while (index < window->scroll_pending.count) {
		item = wb_vector_at(&window->scroll_pending, index);
		if (item->kind != BIND_SCROLL_SETTLING || (item->snaps && window->scroll_snap_due > window->now)) {
			index++;
			continue;
		}

		/* A scroller that snaps comes to rest first; that may change the list, which is looked at again from the start. */
		if (item->snaps) {
			item->snaps = 0;
			target = item->target;
			if (window->host.scroll_rest != NULL)
				(void)window->host.scroll_rest(window->host.context, target);
			index = 0;
			continue;
		}
		if (geometry_scroll_find(window, item->target, BIND_SCROLL_END, &other)) {
			geometry_scroll_remove(window, index);
			continue;
		}
		item->kind = BIND_SCROLL_END;
		if (geometry_scroll_wanted(window, item->target))
			moved = 1;
		index++;
	}
	if (!moved)
		return 0;
	status = bind_rendering_request(window);
	if (status != 0)
		return status;

	/* Succeeded: the settled scrolls have their scrollend in the next update. */
	return 0;
}

/* A listener or handler of scroll or scrollend makes the window fire its scroll events (from the next update on). */
void
bind_scroll_watch(
	struct bind_window *window,
	vm_value target,
	const struct vm_string *type)
{
	struct dom_node *node;
	struct bind_window *other;

	if (!vm_string_equal_ascii(type, "scroll") && !vm_string_equal_ascii(type, "scrollend"))
		return;
	other = NULL;
	node = bind_node_of(target);
	if (node != NULL && node->document != NULL)
		other = node->document->view;
	if (node != NULL && node->type == DOM_DOCUMENT)
		other = ((struct dom_document *)node)->view;
	if (!window->scroll_watched) {
		window->scroll_watched = 1;
		if (window->scroll_pending.count != 0)
			(void)bind_rendering_request(window);
	}
	if (other != NULL && other != window && !other->scroll_watched) {
		other->scroll_watched = 1;
		if (other->scroll_pending.count != 0)
			(void)bind_rendering_request(other);
	}
}

/*
 * Asks the next rendering update of a select's window to show the row of its first chosen option when it is a list box (a
 * script chose an option of it: the layout it waits for is done then, once).  A failure for memory loses that scroll only.
 */
void
bind_list_reveal_later(
	struct dom_element *select)
{
	struct bind_window *window;

	window = select->node.document != NULL ? select->node.document->view : NULL;
	if (window == NULL || window->detached || window->document != select->node.document)
		return;
	if (geometry_scroll_add(window, &select->node, BIND_SCROLL_REVEAL) == 0)
		(void)bind_rendering_request(window);
}

/*
 * Scrolls a list box so that the row of its first chosen option is wholly shown, as little as it takes; its document does not
 * move.  The boxes are in the pixels of the zoom the list box is under, its scroll position in its own.
 */
static void
geometry_list_reveal(
	struct bind_window *window,
	struct dom_element *select)
{
	struct dom_node *option;
	struct bind_box port;
	struct bind_box box;
	double dy;

	if (dom_select_list_rows(select) == 0)
		return;
	for (option = dom_select_option_next(&select->node, NULL); option != NULL; option = dom_select_option_next(&select->node, option)) {
		if (((struct dom_element *)option)->option_selected)
			break;
	}
	if (option == NULL || !geometry_box(window, select, &port) || !port.scrolls || !geometry_box(window, (struct dom_element *)option, &box))
		return;
	dy = geometry_align_distance(ALIGN_NEAREST, port.scroll_flip_y, box.y, box.y + box.height, port.y + port.border_top,
	    port.y + port.height - port.border_bottom);
	if (port.zoom > 0.0)
		dy /= port.zoom;
	if (dy != 0.0)
		(void)geometry_element_scroll(window, select, select->scroll_x, 0, select->scroll_y + dy, 1, 0, SCROLL_INSTANT, NULL);
}

/* Marks the targets of the scroll events that wait. */
void
bind_scroll_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	const struct bind_scroll_pending *item;
	size_t index;

	for (index = 0; index < window->scroll_pending.count; index++) {
		item = wb_vector_at(&window->scroll_pending, index);
		vm_heap_mark(heap, &item->target->cell);
	}
}

/*
 * The scroll steps of a rendering update: the scroll and scrollend events that wait, in the order they
 * came (one at a document bubbles to its window; one at an element does not bubble).  The ones of a user's
 * scroll that has not settled stay; events that come while these run wait for the next update.
 */
int
bind_scroll_steps(
	struct bind_window *window)
{
	struct wb_vector taken;
	struct bind_scroll_pending *item;
	struct bind_scroll_pending kept;
	struct vm_cell **roots;
	size_t index;
	size_t count;
	int canceled;
	int status;

	if (window->scroll_pending.count == 0 || window->detached)
		return 0;

	/* The list boxes to show a row of scroll first (a connected one is the document's, which holds it); their events join the rest. */
	index = 0;
	while (index < window->scroll_pending.count) {
		item = wb_vector_at(&window->scroll_pending, index);
		if (item->kind != BIND_SCROLL_REVEAL) {
			index++;
			continue;
		}
		kept = *item;
		geometry_scroll_remove(window, index);
		if (kept.target->document == window->document && dom_is_connected(kept.target))
			geometry_list_reveal(window, (struct dom_element *)kept.target);
	}

	/* The ones to fire leave the list; a settling one stays. */
	wb_vector_init(&taken, sizeof(struct bind_scroll_pending));
	count = 0;
	status = 0;
	for (index = 0; index < window->scroll_pending.count && status == 0; index++) {
		item = wb_vector_at(&window->scroll_pending, index);
		if (item->kind == BIND_SCROLL_SETTLING) {
			kept = *item;
			*(struct bind_scroll_pending *)wb_vector_at(&window->scroll_pending, count) = kept;
			count++;
			continue;
		}
		if (item->target->document != window->document && item->target != &window->document->node)
			continue;
		if (!geometry_scroll_wanted(window, item->target))
			continue;
		status = wb_vector_push(&taken, item);
	}
	window->scroll_pending.count = count;
	if (status != 0) {
		wb_vector_release(&taken);
		return status;
	}

	/* The targets stay alive while the listeners run. */
	roots = NULL;
	if (taken.count != 0) {
		roots = calloc(taken.count, sizeof(*roots));
		if (roots == NULL) {
			wb_vector_release(&taken);
			return ENOMEM;
		}
	}
	for (index = 0; index < taken.count && status == 0; index++) {
		item = wb_vector_at(&taken, index);
		roots[index] = &item->target->cell;
		status = vm_heap_add_root(window->realm->heap, &roots[index]);
		if (status != 0)
			roots[index] = NULL;
	}

	for (index = 0; index < taken.count && status == 0 && !window->detached; index++) {
		item = wb_vector_at(&taken, index);
		status = bind_fire_event(window, item->target, item->kind == BIND_SCROLL_EVENT ? "scroll" : "scrollend",
		    item->target->type == DOM_DOCUMENT ? BIND_EVENT_BUBBLES : 0, &canceled);
		if (status == 0)
			status = bind_checkpoint(window);
	}

	for (index = 0; index < taken.count; index++) {
		if (roots[index] != NULL)
			vm_heap_remove_root(window->realm->heap, &roots[index]);
	}
	free(roots);
	wb_vector_release(&taken);
	if (status != 0)
		return status;

	/* Succeeded: the events that waited were fired. */
	return 0;
}

/* Tells whether a scroll event or a list box's row waits for the next rendering update (a settling scroll waits for its time). */
int
bind_scroll_waiting(
	const struct bind_window *window)
{
	const struct bind_scroll_pending *item;
	size_t index;
	int wanted;

	/* Each one that the next update's scroll steps would take up. */
	for (index = 0; index < window->scroll_pending.count; index++) {
		item = wb_vector_at(&window->scroll_pending, index);
		if (item->kind == BIND_SCROLL_SETTLING)
			continue;
		if (item->kind == BIND_SCROLL_REVEAL)
			return 1;

		/* An event nothing may hear is dropped by the steps, and asks for no update. */
		wanted = geometry_scroll_wanted(window, item->target);
		if (wanted)
			return 1;
	}

	/* None to fire. */
	return 0;
}

/* Reports when the user's scrolls settle, when a settling one may be heard (0: none waits). */
int
bind_scroll_settle_due(
	const struct bind_window *window,
	double *due)
{
	const struct bind_scroll_pending *item;
	double settles;
	size_t index;
	int found;

	/* The earliest of the settling ones: one that snaps waits for its rest, another for its scrollend. */
	found = 0;
	for (index = 0; index < window->scroll_pending.count; index++) {
		item = wb_vector_at(&window->scroll_pending, index);
		if (item->kind != BIND_SCROLL_SETTLING || (!item->snaps && !geometry_scroll_wanted(window, item->target)))
			continue;
		settles = window->scroll_settle_due;
		if (item->snaps)
			settles = window->scroll_snap_due;
		if (!found || settles < *due)
			*due = settles;
		found = 1;
	}

	/* Succeeded: whether one waits. */
	return found;
}

/* Finds the DOMRectList a method's this value is, throwing a TypeError otherwise. */
static int
geometry_rect_list_of(
	struct vm_realm *realm,
	vm_value this_value,
	struct vm_object **list)
{
	struct vm_object *object;
	int is_object;
	int status;

	/* An object getClientRects made, with the list's policy. */
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}
	object = vm_object_of(this_value);
	if (object->kind != VM_KIND_PLATFORM || object->native_operations != &geometry_rect_list_native) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the list. */
	*list = object;
	return 0;
}

/* Reports how many rectangles a DOMRectList has (length). */
static int
geometry_rect_list_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *list;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The list. */
	status = geometry_rect_list_of(realm, this_value, &list);
	if (status != 0)
		return status;

	/* Succeeded: its number. */
	*result = vm_value_double((double)list->reserved);
	return 0;
}

/* Finds the rectangle at a place in a DOMRectList, or null past the end (item). */
static int
geometry_rect_list_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value list;
	uint32_t index;
	struct vm_object *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &list);

	/* The list and the place. */
	status = geometry_rect_list_of(realm, this_value, &made);
	if (status != 0)
		return status;
	list = vm_value_cell(made);
	status = vm_to_uint32(realm, js_argument(args, count, 0), &index);
	if (status != 0)
		return status;

	/* A place past the end has no rectangle. */
	if (index >= vm_object_now(vm_object_of(list))->reserved) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the rectangle, an entry the list was made with. */
	status = vm_object_get(realm->heap, vm_object_of(list), vm_value_int32((int32_t)index), result);
	if (status != 0)
		return status;
	return 0;
}

/* Refuses to define an index, which has no setter, and leaves every other key ordinary. */
static int
geometry_rect_list_define(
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

	/* An index is refused. */
	*handled = bind_legacy_index_key(key, &index);
	*done = 0;
	return 0;
}

/* Keeps the indices of the rectangles, and leaves every other key ordinary. */
static int
geometry_rect_list_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	uint32_t index;
	int is_index;

	UNUSED_PARAMETER(heap);

	/* An index with a rectangle stays; every other key is deleted as an ordinary property. */
	*handled = 0;
	*deleted = 1;
	is_index = bind_legacy_index_key(key, &index);
	if (is_index && index < vm_object_now(object)->reserved) {
		*handled = 1;
		*deleted = 0;
	}
	return 0;
}

/* Refuses to seal a DOMRectList, as a platform object with indices. */
static int
geometry_rect_list_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refused before any state changes. */
	*allowed = 0;
	return 0;
}
