/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Select option membership follows current ordinary DOM ancestry without cached script state. */

#include "dom/dom.h"

/* The display size is saturated here; it is far above any number of rows. */
#define SELECT_SIZE_MAX	10000

static int select_html(const struct dom_node *node, int tag);
static struct dom_node *select_ancestor(struct dom_node *node);
static int select_disabled(struct dom_node *node);
static int select_size_value(struct dom_node *select);
static int select_display_size(struct dom_node *select);
static void select_prefer(struct dom_node *select, struct dom_node *preferred);
static struct dom_node *select_subtree_next(struct dom_node *root, struct dom_node *node);
static struct dom_node *select_tree_preferred(struct dom_node *root, struct dom_node *owner);
static void select_chosen(struct dom_node *select);
static void select_settle(struct dom_node *select);
static void select_leave(struct dom_node *select, struct dom_node *option);
static void select_restyle(struct dom_node *select);

/*
 * Finds the actual select owning an option in the current ordinary tree.
 */
struct dom_node *
dom_option_select(
	struct dom_node *option)
{
	struct dom_node *ancestor;
	int grouped;
	int actual;

	/* Only exact HTML options supply select membership. */
	actual = select_html(option, DOM_TAG_OPTION);
	if (!actual)
		return NULL;

	/* Blocking option containers and multiple optgroups terminate the owner search. */
	grouped = 0;
	ancestor = option->parent;
	while (ancestor != NULL) {
		/* Datalist descendants do not participate in an outer select's option list. */
		actual = select_html(ancestor, DOM_TAG_DATALIST);
		if (actual)
			return NULL;

		/* A separator prevents a deeper option from joining an outer select. */
		actual = select_html(ancestor, DOM_TAG_HR);
		if (actual)
			return NULL;

		/* Nested options do not supply members of their outer select. */
		actual = select_html(ancestor, DOM_TAG_OPTION);
		if (actual)
			return NULL;

		/* At most one group can occur between an option and its owner. */
		actual = select_html(ancestor, DOM_TAG_OPTGROUP);
		if (actual) {
			/* A second group does not belong to the option list of an outer select. */
			if (grouped)
				return NULL;

			/* Remember the group so a second one terminates the ownership search. */
			grouped = 1;
		}

		/* The first actual select is the option's current native owner. */
		actual = select_html(ancestor, DOM_TAG_SELECT);
		if (actual)
			return ancestor;

		/* Search the next ordinary ancestor after this one supplied no select. */
		ancestor = ancestor->parent;
	}

	/* Detached or blocked options have no owning select. */
	return NULL;
}

/*
 * Advances through the current native select option list in tree order.
 */
struct dom_node *
dom_select_option_next(
	struct dom_node *select,
	struct dom_node *previous)
{
	struct dom_node *node;
	struct dom_node *owner;

	/* Start at the actual root or the last member without retaining a snapshot. */
	node = previous;
	if (node == NULL)
		node = select;

	/* Walk ordinary descendants and return only options currently owned by this select. */
	while (node != NULL) {
		/* A child starts the next subtree before any following sibling is visited. */
		if (node->first_child != NULL) {
			node = node->first_child;
		} else {
			/* Climb to the next subtree without leaving the requested select. */
			while (node != select && node->next == NULL)
				node = node->parent;

			/* The root's next sibling belongs to a different option list. */
			if (node == select)
				return NULL;

			/* Visit the following subtree after finding an ancestor with a sibling. */
			node = node->next;
		}

		/* Derive membership from the complete current ancestor chain. */
		owner = dom_option_select(node);
		if (owner == select)
			return node;
	}

	/* Exhausted: no eligible option follows the supplied member. */
	return NULL;
}

/*
 * Normalizes the owned option states of a single select without invoking script.
 */
void
dom_select_reset(
	struct dom_node *select)
{
	struct dom_node *node;
	struct dom_element *option;
	struct dom_element *last;
	struct dom_element *first;
	struct vm_string *attribute;
	int disabled;
	int size;
	int changed;

	/* Optional detached owners and multiple-select lists need no single-selection fallback. */
	if (select == NULL)
		return;

	/* Multiple selection preserves every member's independent selectedness. */
	attribute = dom_attribute_ascii((struct dom_element *)select, "multiple");
	if (attribute != NULL)
		return;

	/* Keep the last selected member and remember the first enabled fallback candidate. */
	changed = 0;
	last = NULL;
	first = NULL;
	node = dom_select_option_next(select, NULL);
	while (node != NULL) {
		/* Keep only the last explicitly selected member of this single-select list. */
		option = (struct dom_element *)node;
		if (option->option_selected) {
			/* Later selected members take precedence during ordinary normalization. */
			if (last != NULL) {
				last->option_selected = 0;
				changed = 1;
			}

			/* Retain this selected candidate until a later selected member replaces it. */
			last = option;
		}

		/* Disabled options remain selected when explicit, but never supply automatic fallback. */
		if (first == NULL) {
			disabled = select_disabled(node);
			if (!disabled)
				first = option;
		}

		/* Membership always comes from the current actual option owner algorithm. */
		node = dom_select_option_next(select, node);
	}

	/* Explicit list-box display sizes allow a list to have no selected option. */
	size = select_display_size(select);
	if (last == NULL &&
	    first != NULL &&
	    size == 1) {
		first->option_selected = 1;
		last = first;
		changed = 1;
	}

	/* Remember the selected member, if any, for later changes of the list. */
	((struct dom_element *)select)->select_selected = last != NULL ? &last->node : NULL;
	dom_node_barrier(select, last);

	/* Options whose selectedness this changed are styled again (:checked). */
	if (changed)
		select_restyle(select);

	/* Succeeded: this single-select list now has its required explicit or fallback selection. */
	return;
}

/*
 * Updates an option's owned selectedness and dirtiness without altering its default attribute.
 */
void
dom_option_set_selected(
	struct dom_element *option,
	int selected,
	int dirty)
{
	struct dom_node *owner;

	/* Normalize every nonzero request to the native selectedness flag without allocating. */
	if (selected != 0)
		selected = 1;

	/* Native option accessors observe the assigned state independently of its content attribute. */
	option->option_selected = selected;

	/* Script assignment prevents subsequent selected-attribute changes from replacing current state. */
	if (dirty)
		option->option_dirty = 1;

	/* Resolve the live owner after the option's current selectedness is published. */
	owner = dom_option_select(&option->node);

	/* A new single-select selection clears peers without dirtying their default reflection. */
	if (selected)
		select_prefer(owner, &option->node);

	/* Restore the owner's fallback rules after either selection or deselection. */
	dom_select_reset(owner);

	/* Invalidate generation-based Document observers after the native option transition; the owner's whole list is what shows it. */
	dom_note_change(owner != NULL ? owner : &option->node, DOM_CHANGE_STATE, NULL, NULL);

	/* Succeeded: current option state and its owner's selection rules agree. */
	return;
}

/*
 * Reconciles current option owners after a complete subtree insertion or removal.
 */
void
dom_select_tree_changed(
	struct dom_node *root)
{
	struct dom_node *node;
	struct dom_node *owner;
	struct dom_node *old;
	struct dom_node *preferred;
	struct dom_node *done;
	struct dom_element *option;
	int actual;

	/* Skips subtrees containing no options, and insertions outside any enclosing select (a moving one may have left a select). */
	if ((root->flags & DOM_NODE_HAS_OPTION) == 0U)
		return;
	if (root->parent != NULL && !root->document->moving && select_ancestor(root) == NULL)
		return;

	/* The linked tree is already consistent; normalization cannot allocate or trigger GC. */
	done = NULL;
	node = root;
	while (node != NULL) {
		actual = select_html(node, DOM_TAG_OPTION);
		if (actual) {
			/* The cache is an actual traced owner, never a realm or script-visible collection. */
			option = (struct dom_element *)node;
			owner = dom_option_select(node);
			old = option->option_select;
			option->option_select = owner;
			dom_node_barrier(&option->node, owner);

			/* Reconcile both cached and current owners after a membership change. */
			if (old != owner) {
				/* The last selected incoming subtree member wins over an existing destination peer; the other members of the same owner find it done. */
				preferred = NULL;
				if (owner != done) {
					preferred = select_tree_preferred(root, owner);
					select_prefer(owner, preferred);
					done = owner;
				}
				select_leave(old, node);
				select_settle(owner);

				/* A chosen option that came in is shown by its list box. */
				if (preferred != NULL)
					select_chosen(owner);
			}
		}

		/* Visit every ordinary descendant, stopping before the root's next sibling. */
		node = select_subtree_next(root, node);
	}

	/* Succeeded: every incoming option cache names its actual current ordinary owner. */
	return;
}

/*
 * Applies select-family attribute transitions after actual no-namespace mutation.
 */
void
dom_select_attribute_changed(
	struct dom_element *element,
	struct vm_string *name,
	int before,
	int after)
{
	struct dom_node *node;
	struct dom_node *owner;
	struct dom_node *member;
	struct dom_element *option;
	int actual;
	int matches;
	int kept;

	/* Attribute names remain exact and their presence transition is already committed. */
	node = &element->node;
	actual = select_html(node, DOM_TAG_OPTION);
	if (actual) {
		/* Only a selected-attribute presence transition can change default selectedness. */
		matches = vm_string_equal_ascii(name, "selected");
		if (matches && before != after) {
			/* Dirty selectedness is independent of subsequent default attribute changes. */
			if (!element->option_dirty) {
				dom_option_set_selected(element, after, 0);

				/* An option the attribute chose is shown by its list box. */
				if (after)
					select_chosen(dom_option_select(node));
			} else {
				/* Dirty defaults still request ordinary fallback without overwriting owned state. */
				owner = dom_option_select(node);
				dom_select_reset(owner);
			}

			/* This committed default-presence transition has no other select-family meaning. */
			return;
		}

		/* Disabled presence can affect the first enabled single-select fallback. */
		matches = vm_string_equal_ascii(name, "disabled");
		if (matches && before != after) {
			owner = dom_option_select(node);
			dom_select_reset(owner);
		}

		/* Other option attributes never overwrite owned selectedness or dirtiness. */
		return;
	}

	/* Group disabling affects its owning option list without creating reflected IDL features. */
	actual = select_html(node, DOM_TAG_OPTGROUP);
	matches = vm_string_equal_ascii(name, "disabled");
	if (actual &&
	    matches &&
	    before != after) {
		owner = select_ancestor(node);
		dom_select_reset(owner);
		return;
	}

	/* Only actual selects have display-size and multiple normalization hooks. */
	actual = select_html(node, DOM_TAG_SELECT);
	if (!actual)
		return;

	/* Size changes can add or suppress automatic single-select fallback. */
	matches = vm_string_equal_ascii(name, "size");
	if (matches) {
		dom_select_reset(node);
		return;
	}

	/* Removing multiple retains the first selected member, independent of ordinary last-wins repair. */
	matches = vm_string_equal_ascii(name, "multiple");
	if (!matches || before == after)
		return;

	/* Removing multiple preserves the first explicit selection before normal fallback runs. */
	if (!after) {
		kept = 0;

		/* Visit every current option and keep only the earliest selected member. */
		member = dom_select_option_next(node, NULL);
		while (member != NULL) {
			/* Unselected members cannot consume the one preserved selection. */
			option = (struct dom_element *)member;
			if (option->option_selected) {
				/* Only the first existing selection survives this attribute transition. */
				if (kept)
					option->option_selected = 0;

				/* Later selected members must yield to the selection already preserved. */
				kept = 1;
			}

			/* Continue in current option tree order, ignoring foreign and blocked descendants. */
			member = dom_select_option_next(node, member);
		}
	}

	/* Added or removed multiple updates single-selection fallback according to the new attribute. */
	dom_select_reset(node);

	/* Succeeded: current selectedness follows the committed select-family attribute. */
	return;
}

/* Tells a select's document that markup or a change of the tree chose an option of it (nothing for no select). */
static void
select_chosen(
	struct dom_node *select)
{
	struct dom_document *document;

	if (select == NULL)
		return;
	document = select->document;
	if (document->select_chosen != NULL)
		document->select_chosen(document, (struct dom_element *)select);
}

/*
 * Restores a select's selection rules after its option list gained or lost
 * members none of which was chosen.  An option that is still selected in it,
 * or a list box (which has no fallback), leaves nothing to do, since the list
 * had at most one selected option before; otherwise the whole list is reset.
 */
static void
select_settle(
	struct dom_node *select)
{
	struct dom_element *element;
	struct dom_node *kept;

	if (select == NULL)
		return;

	/* An option it remembers is of no use once it is no longer a selected member. */
	element = (struct dom_element *)select;
	kept = element->select_selected;
	if (kept != NULL &&
	    (!((struct dom_element *)kept)->option_selected ||
	     dom_option_select(kept) != select)) {
		element->select_selected = NULL;
		kept = NULL;
	}

	/* Only a single drop-down list with no selected member needs the fallback of a full reset. */
	if (kept != NULL || select_display_size(select) != 1)
		return;
	dom_select_reset(select);
}

/*
 * Restores a select's selection rules after an option left its list.  When
 * the option was the selected one it remembered, the list had no other
 * selected option, so the first enabled one is all a reset would choose and
 * the walk stops there; otherwise this is select_settle.
 */
static void
select_leave(
	struct dom_node *select,
	struct dom_node *option)
{
	struct dom_element *element;
	struct dom_node *node;

	if (select == NULL)
		return;

	/* An option that was not the remembered selected member changes nothing a settle would not. */
	element = (struct dom_element *)select;
	if (element->select_selected != option ||
	    !((struct dom_element *)option)->option_selected) {
		select_settle(select);
		return;
	}

	/* The selected member is gone; a multiple list or a list box has no fallback to give. */
	element->select_selected = NULL;
	if (dom_attribute_ascii(element, "multiple") != NULL ||
	    select_display_size(select) != 1)
		return;

	/* With no selected member left, a reset would choose the first enabled option alone. */
	node = dom_select_option_next(select, NULL);
	while (node != NULL && select_disabled(node))
		node = dom_select_option_next(select, node);
	if (node != NULL) {
		((struct dom_element *)node)->option_selected = 1;
		element->select_selected = node;
		dom_node_barrier(&element->node, node);
		select_restyle(select);
	}
}

/* Tells a select's document that options of it have a different selectedness, which their style can show (:checked). */
static void
select_restyle(
	struct dom_node *select)
{
	dom_note_change(select, DOM_CHANGE_STATE, NULL, NULL);
}

/* Distinguishes exact HTML local names from folded XML and foreign tags. */
static int
select_html(
	const struct dom_node *node,
	int tag)
{
	const struct dom_element *element;
	const char *name;
	int actual;

	/* Optional nodes and non-elements cannot own or join an option list. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* Inspect namespace and tag fields only after native element identity is established. */
	element = (const struct dom_element *)node;

	/* Internal folded tag codes never override namespace or exact local case. */
	if (element->ns != DOM_NS_HTML || element->tag != tag)
		return 0;

	/* Exact local spelling rejects case lookalikes in XML Documents. */
	name = dom_tag_name(tag);
	actual = vm_string_equal_ascii(element->local_name, name);

	/* Succeeded: this identity check does not allocate or invoke script. */
	return actual;
}

/* Finds a nearest actual select while honoring option-list blocking ancestors. */
static struct dom_node *
select_ancestor(
	struct dom_node *node)
{
	struct dom_node *ancestor;
	int grouped;
	int actual;

	/* An option list may cross one group and ordinary wrappers, but no blocking container. */
	grouped = 0;
	ancestor = node->parent;
	while (ancestor != NULL) {
		/* Options cannot act as transparent containers for an outer option list. */
		actual = select_html(ancestor, DOM_TAG_OPTION);
		if (actual)
			return NULL;

		/* Datalists terminate the search for a select owner. */
		actual = select_html(ancestor, DOM_TAG_DATALIST);
		if (actual)
			return NULL;

		/* Separators block a nested option list from an outer select. */
		actual = select_html(ancestor, DOM_TAG_HR);
		if (actual)
			return NULL;

		/* A second group makes the ancestor chain ineligible for option membership. */
		actual = select_html(ancestor, DOM_TAG_OPTGROUP);
		if (actual) {
			/* Two nested groups block membership of the outer select. */
			if (grouped)
				return NULL;

			/* Remember this group before searching farther toward the select. */
			grouped = 1;
		}

		/* An actual nearest select terminates the ordinary ancestor search. */
		actual = select_html(ancestor, DOM_TAG_SELECT);
		if (actual)
			return ancestor;

		/* Continue across an ordinary wrapper which supplied no owner or blocker. */
		ancestor = ancestor->parent;
	}

	/* No ordinary ancestor establishes option ownership. */
	return NULL;
}

/* Classifies option disability for automatic selection, independently of select disabling. */
static int
select_disabled(
	struct dom_node *node)
{
	struct vm_string *attribute;
	struct dom_node *ancestor;
	int actual;

	/* An option's own disabled attribute always suppresses automatic fallback. */
	attribute = dom_attribute_ascii((struct dom_element *)node, "disabled");
	if (attribute != NULL)
		return 1;

	/* The nearest optgroup contributes disability until a blocking container or select is reached. */
	ancestor = node->parent;
	while (ancestor != NULL) {
		/* A reached select contributes no option disability of its own. */
		actual = select_html(ancestor, DOM_TAG_SELECT);
		if (actual)
			return 0;

		/* A containing option ends the search before any outer group can disable this one. */
		actual = select_html(ancestor, DOM_TAG_OPTION);
		if (actual)
			return 0;

		/* A datalist isolates its descendants from an outer optgroup. */
		actual = select_html(ancestor, DOM_TAG_DATALIST);
		if (actual)
			return 0;

		/* A separator isolates its descendants from an outer optgroup. */
		actual = select_html(ancestor, DOM_TAG_HR);
		if (actual)
			return 0;

		/* Only the nearest eligible optgroup can supply inherited option disability. */
		actual = select_html(ancestor, DOM_TAG_OPTGROUP);
		if (actual) {
			attribute = dom_attribute_ascii((struct dom_element *)ancestor, "disabled");
			if (attribute != NULL)
				return 1;

			/* Succeeded: the nearest group is enabled, so outer groups do not participate. */
			return 0;
		}

		/* Ordinary wrapper elements do not disable their descendants. */
		ancestor = ancestor->parent;
	}

	/* An option outside any disabling group remains enabled. */
	return 0;
}

/* Parses the size attribute as a nonnegative integer saturated at a large bound; -1 when it is missing or invalid. */
static int
select_size_value(
	struct dom_node *select)
{
	struct vm_string *attribute;
	size_t offset;
	uint16_t unit;
	int size;
	int digit;
	int negative;

	/* A missing size has no value. */
	attribute = dom_attribute_ascii((struct dom_element *)select, "size");
	if (attribute == NULL)
		return -1;

	/* The nonnegative-integer parser skips ASCII whitespace and accepts an optional plus. */
	offset = 0;
	while (offset < attribute->length) {
		unit = vm_string_at(attribute, offset);
		if (unit != ' ' &&
		    unit != '\t' &&
		    unit != '\r' &&
		    unit != '\n' &&
		    unit != '\f')
			break;

		/* Consume this permitted whitespace unit before inspecting the integer token. */
		offset++;
	}

	/* A missing digit sequence has no value. */
	if (offset == attribute->length)
		return -1;

	/* Integer parsing accepts negative zero, while negative nonzero is not nonnegative. */
	unit = vm_string_at(attribute, offset);
	negative = 0;
	if (unit == '-') {
		negative = 1;
		offset++;
	} else if (unit == '+') {
		offset++;
	}

	/* Accumulate zero, one or greater-than-one while preserving arbitrarily long valid digit strings. */
	size = 0;
	digit = 0;
	while (offset < attribute->length) {
		unit = vm_string_at(attribute, offset);
		if (unit < '0' || unit > '9')
			break;

		/* Remember a real digit so an empty numeric token falls back to the default. */
		digit = 1;

		/* Saturate at a bound that is far above any row count without overflowing a long digit string. */
		if (size < SELECT_SIZE_MAX) {
			size = size * 10 + unit - '0';
			if (size > SELECT_SIZE_MAX)
				size = SELECT_SIZE_MAX;
		}

		/* Trailing non-digits terminate the parsed unsigned prefix. */
		offset++;
	}

	/* Invalid unsigned prefixes have no value instead of a negative display size. */
	if (!digit ||
	    (negative &&
	     size != 0))
		return -1;

	/* Succeeded: the saturated size. */
	return size;
}

/* Parses only the display-size classes needed by single-select fallback without integer overflow. */
static int
select_display_size(
	struct dom_node *select)
{
	int size;

	/* A missing or invalid size defaults to one here, because multiple lists already bypass normalization. */
	size = select_size_value(select);
	if (size < 0)
		return 1;

	/* All values above one have the same fallback behavior. */
	if (size > 2)
		return 2;
	return size;
}

/* Makes a preferred option the sole selected member without changing peer dirtiness. */
static void
select_prefer(
	struct dom_node *select,
	struct dom_node *preferred)
{
	struct vm_string *attribute;
	struct dom_node *node;
	struct dom_element *option;
	int changed;

	/* Detached owners and absent preferred candidates need no exclusive selection. */
	if (select == NULL || preferred == NULL)
		return;

	/* Multiple-select owners preserve independent selectedness for every peer. */
	attribute = dom_attribute_ascii((struct dom_element *)select, "multiple");
	if (attribute != NULL)
		return;

	/* Clear all other current option members, including disabled ones, without touching defaults. */
	changed = 0;
	node = dom_select_option_next(select, NULL);
	while (node != NULL) {
		/* Preserve the preferred member and clear only other current selections. */
		option = (struct dom_element *)node;
		if (node != preferred && option->option_selected) {
			option->option_selected = 0;
			changed = 1;
		}

		/* Derive the next peer from live ordinary ownership without a cached list. */
		node = dom_select_option_next(select, node);
	}
	((struct dom_element *)select)->select_selected = preferred;
	dom_node_barrier(select, preferred);

	/* Options this cleared are styled again (:checked). */
	if (changed)
		select_restyle(select);

	/* Succeeded: only the requested option remains selected in this single-select owner. */
	return;
}

/* Advances through a finite ordinary subtree without entering separate template contents. */
static struct dom_node *
select_subtree_next(
	struct dom_node *root,
	struct dom_node *node)
{
	struct dom_node *child;

	/* Descendant preorder prefers the first child whose subtree carries an option. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if ((child->flags & DOM_NODE_HAS_OPTION) != 0U)
			return child;
	}

	/* Find a later marked sibling without crossing the supplied root's boundary. */
	while (node != root) {
		for (child = node->next; child != NULL; child = child->next) {
			if ((child->flags & DOM_NODE_HAS_OPTION) != 0U)
				return child;
		}
		node = node->parent;
	}

	/* No further option-bearing node remains inside the requested subtree. */
	return NULL;
}

/* Finds the last selected member of an incoming subtree for one actual destination owner. */
static struct dom_node *
select_tree_preferred(
	struct dom_node *root,
	struct dom_node *owner)
{
	struct dom_node *node;
	struct dom_node *actual;
	struct dom_node *preferred;
	struct dom_element *option;
	int html;

	/* Detached subtrees cannot establish exclusive selection in any owner. */
	if (owner == NULL)
		return NULL;

	/* Select only owned current option members from the incoming ordinary subtree. */
	preferred = NULL;
	node = root;
	while (node != NULL) {
		html = select_html(node, DOM_TAG_OPTION);
		if (html) {
			/* A selected incoming option is preferred only for its actual current owner. */
			option = (struct dom_element *)node;
			actual = dom_option_select(node);
			if (actual == owner && option->option_selected)
				preferred = node;
		}

		/* Continue through the incoming subtree while leaving outside peers untouched. */
		node = select_subtree_next(root, node);
	}

	/* Succeeded: this candidate preserves incoming selectedness before peers are normalized. */
	return preferred;
}

/*
 * Counts the rows a select shows when it is drawn as a list box: its display
 * size, or four when it has none (a multiple select without one); 0 when it
 * is drawn as a drop-down menu (a single select whose display size is at
 * most one).
 */
int
dom_select_list_rows(
	struct dom_element *select)
{
	int size;
	int multiple;

	/* A single select of at most one row is a drop-down menu. */
	size = select_size_value(&select->node);
	multiple = dom_attribute_ascii(select, "multiple") != NULL;
	if (!multiple && size <= 1)
		return 0;

	/* A list box without a usable size shows four rows. */
	if (size < 1)
		return 4;
	return size;
}

/*
 * Advances through the rows of a list box in tree order: its option
 * children, and each optgroup child (its label's row) followed by the
 * options in it.  *nested says the row is an option in an optgroup.
 */
struct dom_node *
dom_select_row_next(
	struct dom_node *select,
	struct dom_node *previous,
	int *nested)
{
	struct dom_node *node;
	struct dom_node *group;

	/* Where the next row is looked for: inside a group just entered or being walked, else among the select's children. */
	*nested = 0;
	group = NULL;
	if (previous == NULL) {
		node = select->first_child;
	} else if (previous->parent == select && select_html(previous, DOM_TAG_OPTGROUP)) {
		group = previous;
		node = previous->first_child;
	} else if (previous->parent != select) {
		group = previous->parent;
		node = previous->next;
	} else {
		node = previous->next;
	}

	/* An option in the group is a nested row. */
	if (group != NULL) {
		for (; node != NULL; node = node->next) {
			if (select_html(node, DOM_TAG_OPTION)) {
				*nested = 1;
				return node;
			}
		}
		node = group->next;
	}

	/* Otherwise the next option or optgroup among the select's children. */
	for (; node != NULL; node = node->next) {
		if (select_html(node, DOM_TAG_OPTION) || select_html(node, DOM_TAG_OPTGROUP))
			return node;
	}
	return NULL;
}

/*
 * Changes the selection of a select as the person chose an option of it:
 * that option alone (DOM_SELECT_ONLY), that option toggled and the others
 * kept (DOM_SELECT_TOGGLE), or the enabled options from the anchor to that
 * option alone (DOM_SELECT_RANGE; the option alone when the anchor is not
 * of the select).  A select that is not multiple takes the option alone.
 * The options whose selectedness changed become dirty.  Returns whether
 * any changed.
 */
int
dom_select_choose(
	struct dom_element *select,
	struct dom_element *option,
	struct dom_element *anchor,
	int how)
{
	struct dom_node *node;
	struct dom_element *member;
	int inside;
	int starts;
	int edge;
	int want;
	int changed;

	/* A single select, or a range without an anchor of the select, takes the option alone. */
	if (dom_attribute_ascii(select, "multiple") == NULL)
		how = DOM_SELECT_ONLY;
	if (how == DOM_SELECT_RANGE && (anchor == NULL || dom_option_select(&anchor->node) != &select->node))
		how = DOM_SELECT_ONLY;

	/* Each member in tree order gets the selectedness the choice gives it. */
	changed = 0;
	inside = 0;
	for (node = dom_select_option_next(&select->node, NULL); node != NULL; node = dom_select_option_next(&select->node, node)) {
		member = (struct dom_element *)node;
		if (how == DOM_SELECT_TOGGLE) {
			want = member->option_selected;
			if (member == option)
				want = !want;
		} else if (how == DOM_SELECT_RANGE) {
			edge = member == option || member == anchor;
			starts = edge && !inside;
			want = (inside || edge) && !select_disabled(node);
			if (edge)
				inside = starts && option != anchor;
		} else {
			want = member == option;
		}
		if (want != member->option_selected) {
			member->option_selected = want;
			member->option_dirty = 1;
			changed = 1;
		}
	}

	/* The list shows the new selection. */
	if (changed)
		dom_note_change(&select->node, DOM_CHANGE_STATE, NULL, NULL);
	return changed;
}

/* Remembers each option's selectedness as the person presses in the list box (option_pressed). */
void
dom_select_remember(
	struct dom_element *select)
{
	struct dom_node *node;

	for (node = dom_select_option_next(&select->node, NULL); node != NULL; node = dom_select_option_next(&select->node, node))
		((struct dom_element *)node)->option_pressed = ((struct dom_element *)node)->option_selected;
}

/* Tells whether any option's selectedness differs from what dom_select_remember remembered. */
int
dom_select_changed_since(
	struct dom_element *select)
{
	struct dom_node *node;

	for (node = dom_select_option_next(&select->node, NULL); node != NULL; node = dom_select_option_next(&select->node, node)) {
		if (((struct dom_element *)node)->option_selected != ((struct dom_element *)node)->option_pressed)
			return 1;
	}
	return 0;
}

/*
 * Changes the selection of a select as a drag from a press in its list box gives it: the enabled options from the
 * anchor to the end take state, the other enabled ones what they had at the press (keep) or none; a disabled option
 * keeps what it has.  A select that is not multiple takes the end alone (none when the end is disabled).  The options
 * whose selectedness changed become dirty.  Returns whether any changed.
 */
int
dom_select_drag(
	struct dom_element *select,
	struct dom_element *anchor,
	struct dom_element *end,
	int state,
	int keep)
{
	struct dom_node *node;
	struct dom_element *member;
	int inside;
	int starts;
	int edge;
	int want;
	int changed;

	/* A single select: the end alone. */
	if (dom_attribute_ascii(select, "multiple") == NULL) {
		anchor = end;
		state = 1;
		keep = 0;
	}

	/* Each member in tree order: inside the range, state; outside, its selectedness at the press or none. */
	changed = 0;
	inside = 0;
	for (node = dom_select_option_next(&select->node, NULL); node != NULL; node = dom_select_option_next(&select->node, node)) {
		member = (struct dom_element *)node;
		edge = member == anchor || member == end;
		starts = edge && !inside;
		want = keep ? member->option_pressed : 0;
		if (inside || edge)
			want = state;
		if (edge)
			inside = starts && anchor != end;
		if (select_disabled(node) || want == member->option_selected)
			continue;
		member->option_selected = want;
		member->option_dirty = 1;
		changed = 1;
	}

	/* The list shows the new selection. */
	if (changed)
		dom_note_change(&select->node, DOM_CHANGE_STATE, NULL, NULL);
	return changed;
}

/* Counts the rows of a list box (dom_select_row_next). */
long
dom_select_row_count(
	struct dom_node *select)
{
	struct dom_node *row;
	long count;
	int nested;

	count = 0;
	for (row = dom_select_row_next(select, NULL, &nested); row != NULL; row = dom_select_row_next(select, row, &nested))
		count++;
	return count;
}
