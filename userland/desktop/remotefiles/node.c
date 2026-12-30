/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree of nodes (node.h).  Two hash tables find a node by its number and
 * by its folder and name.  The nodes in the tree stand in one list in the
 * order of their last use; the dropped ones, which wait until nothing holds
 * them, in another.  Nothing here recurses, so that a deep tree cannot use up
 * the stack.
 */

#include "userland/desktop/remotefiles/names.h"
#include "userland/desktop/remotefiles/node.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The buckets of each hash table at the start; they double as the tree grows. */
#define TREE_BUCKETS_FIRST	64U

/* The held nodes one settle passes over at most, so that many held nodes do not make each settle long. */
#define TREE_SKIPS_MOST		4096U

/*
 * Nodes in the order they were last used, the oldest first.
 */
struct tree_list {
	struct rf_node *oldest;
	struct rf_node *newest;
	size_t length;
};

/*
 * One mount's names.  Every node is in the number table; the ones in the tree
 * are also in the name table and, but the top, in the list `live`; the dropped
 * ones are in the list `gone`.
 */
struct rf_tree {
	uint64_t boot;		/* the high half of every number */
	uint64_t sequence;	/* the low half of the next number */
	size_t most;
	void (*release)(void *data);
	struct rf_node *top;
	struct rf_node **numbers;
	struct rf_node **names;
	size_t buckets;		/* of each table, a power of 2 */
	struct tree_list live;
	struct tree_list gone;
};

static char *tree_copy(const char *name);
static struct rf_node *tree_make(struct rf_tree *tree, const char *name, enum rf_kind kind);
static size_t tree_number_bucket(const struct rf_tree *tree, uint64_t number, size_t buckets);
static size_t tree_name_bucket(uint64_t parent, const char *name, size_t buckets);
static void tree_grow(struct rf_tree *tree);
static void tree_number_insert(struct rf_tree *tree, struct rf_node *node);
static void tree_number_remove(struct rf_tree *tree, struct rf_node *node);
static void tree_link(struct rf_tree *tree, struct rf_node *folder, struct rf_node *node);
static void tree_unlink(struct rf_tree *tree, struct rf_node *node);
static void tree_list_add(struct tree_list *list, struct rf_node *node);
static void tree_list_take(struct tree_list *list, struct rf_node *node);
static void tree_touch(struct rf_tree *tree, struct rf_node *node);
static void tree_detach(struct rf_tree *tree, struct rf_node *node);
static void tree_drop_all(struct rf_tree *tree, struct rf_node *node);
static void tree_free(struct rf_tree *tree, struct rf_node *node);
static int tree_is_out(const struct rf_tree *tree, const struct rf_node *node);
static int tree_is_held(const struct rf_node *node);

/*
 * Makes a tree with only its top.
 */
int
rf_tree_open(
	uint64_t boot_seconds,
	size_t most,
	void (*release)(void *data),
	struct rf_tree **tree)
{
	struct rf_tree *made;

	/* Allocates the tree itself. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Fills the fields that need no memory. */
	made->boot = boot_seconds << 32;
	made->sequence = 1;
	made->most = most;
	made->release = release;
	made->buckets = TREE_BUCKETS_FIRST;

	/* Allocates the two tables. */
	made->numbers = calloc(made->buckets, sizeof(*made->numbers));
	if (made->numbers == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Allocates the table of names. */
	made->names = calloc(made->buckets, sizeof(*made->names));
	if (made->names == NULL) {
		free(made->numbers);
		free(made);
		return ENOMEM;
	}

	/* The top is number 1; it is in no list, so it is never let go of. */
	made->top = tree_make(made, "", RF_KIND_FOLDER);
	if (made->top == NULL) {
		free(made->names);
		free(made->numbers);
		free(made);
		return ENOMEM;
	}

	*tree = made;

	/* Succeeded: the tree holds the top. */
	return 0;
}

/*
 * Frees every node, whether or not it is held.
 */
void
rf_tree_close(
	struct rf_tree *tree)
{
	struct rf_node *node;

	/* The nodes in the tree. */
	while (tree->live.oldest != NULL) {
		node = tree->live.oldest;
		tree_list_take(&tree->live, node);
		tree_free(tree, node);
	}

	/* The dropped ones. */
	while (tree->gone.oldest != NULL) {
		node = tree->gone.oldest;
		tree_list_take(&tree->gone, node);
		tree_free(tree, node);
	}

	/* The top and the tables. */
	tree_free(tree, tree->top);
	free(tree->numbers);
	free(tree->names);
	free(tree);
}

/*
 * Gives the top of the tree.
 */
struct rf_node *
rf_tree_top(
	struct rf_tree *tree)
{
	/* The top lives as long as the tree. */
	return tree->top;
}

/*
 * Finds a node by its number.
 */
int
rf_tree_find(
	struct rf_tree *tree,
	uint64_t number,
	struct rf_node **node)
{
	struct rf_node *found;
	size_t bucket;

	/* Looks through the chain of the number. */
	bucket = tree_number_bucket(tree, number, tree->buckets);
	found = tree->numbers[bucket];
	while (found != NULL && found->number != number)
		found = found->number_next;

	/* A number that was let go of, or was never given. */
	if (found == NULL)
		return ESTALE;

	/* A node the kernel asks for is in use. */
	tree_touch(tree, found);
	*node = found;

	/* Succeeded: node is the one of the number. */
	return 0;
}

/*
 * Finds the node of a name in a folder, without making one.
 */
struct rf_node *
rf_tree_child(
	struct rf_tree *tree,
	struct rf_node *folder,
	const char *name)
{
	struct rf_node *found;
	size_t bucket;
	int differ;

	/* Looks through the chain of the folder and name. */
	bucket = tree_name_bucket(folder->number, name, tree->buckets);
	for (found = tree->names[bucket]; found != NULL; found = found->name_next) {
		/* A name in another folder is another node. */
		if (found->parent != folder)
			continue;
		differ = strcmp(found->name, name);
		if (differ == 0)
			break;
	}

	/* NULL when the name is not known. */
	return found;
}

/*
 * Gives the node of a name in a folder, making it if it is not known.
 */
int
rf_tree_add(
	struct rf_tree *tree,
	struct rf_node *folder,
	const char *name,
	enum rf_kind kind,
	struct rf_node **node)
{
	struct rf_node *existing;
	struct rf_node *made;
	int out;
	int error;

	/* A dropped folder takes no new names. */
	out = tree_is_out(tree, folder);
	if (out != 0)
		return ENOENT;

	/* Refuses a name no path could carry. */
	error = rf_name_check(name, RF_NAME_MOST);
	if (error != 0)
		return error;

	/* The same name of the same kind is the same node. */
	existing = rf_tree_child(tree, folder, name);
	if (existing != NULL && existing->kind == kind) {
		tree_touch(tree, existing);
		*node = existing;

		/* Succeeded: the name was already known. */
		return 0;
	}

	/* The numbers of this mount are used up. */
	if (tree->sequence > 0xffffffffULL)
		return ENOSPC;

	/* Makes the node before anything is changed, so that a failure changes nothing. */
	made = tree_make(tree, name, kind);
	if (made == NULL)
		return ENOMEM;

	/* What had the name with another kind is not the same thing. */
	if (existing != NULL)
		tree_drop_all(tree, existing);

	/* Puts the node into its folder as the newest one. */
	tree_link(tree, folder, made);
	tree_list_add(&tree->live, made);
	*node = made;

	/* Succeeded: node is the name's. */
	return 0;
}

/*
 * Writes the path of a node from the top.
 */
int
rf_tree_path(
	const struct rf_tree *tree,
	const struct rf_node *node,
	char *path,
	size_t size)
{
	const struct rf_node *at;
	size_t length;
	size_t end;
	size_t part;
	int out;

	/* A dropped node has no path. */
	out = tree_is_out(tree, node);
	if (out != 0)
		return ENOENT;

	/* Measures the names and the "/" between them. */
	length = 0;
	for (at = node; at != tree->top; at = at->parent) {
		/* Every name but the first one counted is followed by a "/". */
		if (length != 0)
			length++;
		length += strlen(at->name);

		/* A tree can grow deeper than any path may be. */
		if (length > RF_PATH_MOST)
			return ENAMETOOLONG;
	}

	/* The path and its NUL must fit. */
	if (length >= size)
		return ENAMETOOLONG;

	/* Writes from the end towards the start, walking up. */
	end = length;
	path[end] = '\0';
	for (at = node; at != tree->top; at = at->parent) {
		part = strlen(at->name);
		end -= part;
		memcpy(path + end, at->name, part);

		/* Puts the "/" before this name, unless it is the first. */
		if (end != 0) {
			end--;
			path[end] = '/';
		}
	}

	/* Succeeded: path holds the node's path. */
	return 0;
}

/*
 * Moves a node to a name in a folder.  What is below it goes with it.
 */
int
rf_tree_move(
	struct rf_tree *tree,
	struct rf_node *node,
	struct rf_node *folder,
	const char *name)
{
	const struct rf_node *at;
	struct rf_node *existing;
	char *copy;
	char *old_name;
	int node_out;
	int folder_out;
	int differ;
	int error;

	/* The top cannot move. */
	if (node == tree->top)
		return EINVAL;

	/* Neither end may be dropped. */
	node_out = tree_is_out(tree, node);
	folder_out = tree_is_out(tree, folder);
	if (node_out != 0 || folder_out != 0)
		return ENOENT;

	/* Refuses a name no path could carry. */
	error = rf_name_check(name, RF_NAME_MOST);
	if (error != 0)
		return error;

	/* A folder cannot go below itself. */
	for (at = folder; at != NULL; at = at->parent) {
		/* Reaching the node on the way up means the folder lies below it. */
		if (at == node)
			return EINVAL;
	}

	/* The same name in the same folder is no move. */
	differ = strcmp(node->name, name);
	if (node->parent == folder && differ == 0) {
		tree_touch(tree, node);

		/* Succeeded: nothing had to move. */
		return 0;
	}

	/* Copies the name before anything is changed, so that a failure changes nothing. */
	copy = tree_copy(name);
	if (copy == NULL)
		return ENOMEM;

	/* Takes the node out first, so that dropping what had the new name cannot take it along. */
	tree_unlink(tree, node);
	existing = rf_tree_child(tree, folder, name);
	if (existing != NULL)
		tree_drop_all(tree, existing);

	/* Puts the node under its new name. */
	old_name = node->name;
	node->name = copy;
	free(old_name);
	tree_link(tree, folder, node);
	tree_touch(tree, node);

	/* Succeeded: the node and all below have their new paths. */
	return 0;
}

/*
 * Takes a node and all below it out of the tree.
 */
void
rf_tree_drop(
	struct rf_tree *tree,
	struct rf_node *node)
{
	int out;

	/* The top stays, and a dropped node is already out. */
	if (node == tree->top)
		return;
	out = tree_is_out(tree, node);
	if (out != 0)
		return;

	/* Takes the whole part of the tree out. */
	tree_drop_all(tree, node);
}

/*
 * Lets go of the dropped nodes nothing holds, and of the oldest nodes of the
 * tree while it holds more than it should.
 *
 * A node that is held, or has names below it in the tree, is passed over and
 * becomes the newest, so that the next settle does not look at it first again.
 */
void
rf_tree_settle(
	struct rf_tree *tree)
{
	struct rf_node *node;
	struct rf_node *next;
	size_t live;
	size_t passed;
	size_t in_a_row;
	int held;

	/* The dropped ones go as soon as nothing holds them. */
	for (node = tree->gone.oldest; node != NULL; node = next) {
		next = node->newer;
		held = tree_is_held(node);
		if (held == 0) {
			tree_list_take(&tree->gone, node);
			tree_free(tree, node);
		}
	}

	/* The oldest of the tree go while it is over its limit; the top counts too. */
	passed = 0;
	in_a_row = 0;
	for (;;) {
		/* Nothing more to do once the tree is within its limit. */
		live = tree->live.length + 1;
		if (live <= tree->most)
			break;

		/* A whole round that let go of nothing, or too many passed over, leaves the rest for later. */
		if (in_a_row >= tree->live.length || passed >= TREE_SKIPS_MOST)
			break;

		/* Looks at the oldest node. */
		node = tree->live.oldest;
		if (node == NULL)
			break;

		/* Passes over a node that is held or has names below it. */
		held = tree_is_held(node);
		if (held != 0 || node->first_child != NULL) {
			tree_touch(tree, node);
			passed++;
			in_a_row++;
			continue;
		}

		/* Lets go of it. */
		tree_unlink(tree, node);
		tree_list_take(&tree->live, node);
		tree_free(tree, node);
		in_a_row = 0;
	}
}

/*
 * Counts the nodes the tree holds.
 */
size_t
rf_tree_count(
	const struct rf_tree *tree)
{
	/* The top is in neither list. */
	return tree->live.length + tree->gone.length + 1;
}

/* Copies a name. */
static char *
tree_copy(
	const char *name)
{
	size_t size;
	char *copy;

	/* Allocates room for the name and its NUL. */
	size = strlen(name) + 1;
	copy = malloc(size);
	if (copy == NULL)
		return NULL;

	/* Fills the copy. */
	memcpy(copy, name, size);

	/* Succeeded: the caller owns the copy. */
	return copy;
}

/* Makes a node with the next number and puts it into the number table. */
static struct rf_node *
tree_make(
	struct rf_tree *tree,
	const char *name,
	enum rf_kind kind)
{
	struct rf_node *node;
	size_t held;

	/* Allocates the node. */
	node = calloc(1, sizeof(*node));
	if (node == NULL)
		return NULL;

	/* Allocates its name. */
	node->name = tree_copy(name);
	if (node->name == NULL) {
		free(node);
		return NULL;
	}

	/* The number is never used again while the mount lasts. */
	node->number = tree->boot | tree->sequence;
	tree->sequence++;
	node->kind = kind;

	/* Keeps the chains short; growing that fails only makes them longer. */
	held = tree->live.length + tree->gone.length + 1;
	if (held >= tree->buckets)
		tree_grow(tree);
	tree_number_insert(tree, node);

	/* Succeeded: the node has its number and is not in the tree yet. */
	return node;
}

/* Picks the bucket of a number. */
static size_t
tree_number_bucket(
	const struct rf_tree *tree,
	uint64_t number,
	size_t buckets)
{
	uint64_t mixed;

	/* The sequence is what differs; spreads it over the high bits. */
	mixed = (number - tree->boot) * 0x9e3779b97f4a7c15ULL;
	mixed >>= 32;

	/* The bucket within the table. */
	return (size_t)mixed & (buckets - 1);
}

/* Picks the bucket of a folder and a name (FNV-1a). */
static size_t
tree_name_bucket(
	uint64_t parent,
	const char *name,
	size_t buckets)
{
	uint64_t hash;
	size_t index;

	/* Starts from the folder, so that one name in two folders spreads. */
	hash = 14695981039346656037ULL ^ parent;
	hash *= 1099511628211ULL;

	/* Mixes every byte of the name in. */
	for (index = 0; name[index] != '\0'; index++) {
		hash ^= (unsigned char)name[index];
		hash *= 1099511628211ULL;
	}

	/* Folds the high bits into the low ones. */
	hash ^= hash >> 32;

	/* The bucket within the table. */
	return (size_t)hash & (buckets - 1);
}

/* Doubles both tables; on no memory they stay as they are. */
static void
tree_grow(
	struct rf_tree *tree)
{
	struct rf_node **numbers;
	struct rf_node **names;
	struct rf_node *node;
	struct rf_node *next;
	size_t buckets;
	size_t index;
	size_t bucket;

	/* Allocates both tables before moving anything. */
	buckets = tree->buckets * 2;
	numbers = calloc(buckets, sizeof(*numbers));
	if (numbers == NULL)
		return;

	names = calloc(buckets, sizeof(*names));
	if (names == NULL) {
		free(numbers);
		return;
	}

	/* Moves every chain of the number table. */
	for (index = 0; index < tree->buckets; index++) {
		for (node = tree->numbers[index]; node != NULL; node = next) {
			next = node->number_next;
			bucket = tree_number_bucket(tree, node->number, buckets);
			node->number_next = numbers[bucket];
			numbers[bucket] = node;
		}
	}

	/* Moves every chain of the name table. */
	for (index = 0; index < tree->buckets; index++) {
		for (node = tree->names[index]; node != NULL; node = next) {
			next = node->name_next;
			bucket = tree_name_bucket(node->parent->number, node->name, buckets);
			node->name_next = names[bucket];
			names[bucket] = node;
		}
	}

	/* Puts the new tables in place of the old. */
	free(tree->numbers);
	free(tree->names);
	tree->numbers = numbers;
	tree->names = names;
	tree->buckets = buckets;
}

/* Adds a node to the number table. */
static void
tree_number_insert(
	struct rf_tree *tree,
	struct rf_node *node)
{
	size_t bucket;

	/* Puts it at the head of its chain. */
	bucket = tree_number_bucket(tree, node->number, tree->buckets);
	node->number_next = tree->numbers[bucket];
	tree->numbers[bucket] = node;
}

/* Takes a node out of the number table. */
static void
tree_number_remove(
	struct rf_tree *tree,
	struct rf_node *node)
{
	struct rf_node **at;
	size_t bucket;

	/* Walks its chain. */
	bucket = tree_number_bucket(tree, node->number, tree->buckets);
	for (at = &tree->numbers[bucket]; *at != NULL; at = &(*at)->number_next) {
		/* Takes it out of the chain once it is found. */
		if (*at == node) {
			*at = node->number_next;
			break;
		}
	}
}

/* Puts a node into a folder: its children and the name table. */
static void
tree_link(
	struct rf_tree *tree,
	struct rf_node *folder,
	struct rf_node *node)
{
	size_t bucket;

	/* Puts it at the head of the folder's children. */
	node->parent = folder;
	node->previous_sibling = NULL;
	node->next_sibling = folder->first_child;

	/* The old first child now follows the new one. */
	if (folder->first_child != NULL)
		folder->first_child->previous_sibling = node;
	folder->first_child = node;

	/* Puts it into the name table under the folder. */
	bucket = tree_name_bucket(folder->number, node->name, tree->buckets);
	node->name_next = tree->names[bucket];
	tree->names[bucket] = node;
}

/* Takes a node out of its folder and the name table; its own children stay. */
static void
tree_unlink(
	struct rf_tree *tree,
	struct rf_node *node)
{
	struct rf_node **at;
	size_t bucket;

	/* Finds its place in the chain while it still has its folder. */
	bucket = tree_name_bucket(node->parent->number, node->name, tree->buckets);
	for (at = &tree->names[bucket]; *at != NULL; at = &(*at)->name_next) {
		/* Takes it out of the chain once it is found. */
		if (*at == node) {
			*at = node->name_next;
			break;
		}
	}

	/* Closes the gap among the children of the folder. */
	if (node->previous_sibling != NULL)
		node->previous_sibling->next_sibling = node->next_sibling;
	else
		node->parent->first_child = node->next_sibling;

	/* The next sibling, when there is one, points back past it. */
	if (node->next_sibling != NULL)
		node->next_sibling->previous_sibling = node->previous_sibling;

	/* It is in no folder now. */
	node->parent = NULL;
	node->next_sibling = NULL;
	node->previous_sibling = NULL;
	node->name_next = NULL;
}

/* Appends a node to a list as the newest. */
static void
tree_list_add(
	struct tree_list *list,
	struct rf_node *node)
{
	node->newer = NULL;
	node->older = list->newest;

	/* Links after the old newest, or starts an empty list. */
	if (list->newest != NULL)
		list->newest->newer = node;
	else
		list->oldest = node;
	list->newest = node;
	list->length++;
}

/* Removes a node from a list. */
static void
tree_list_take(
	struct tree_list *list,
	struct rf_node *node)
{
	/* Closes the gap on the older side. */
	if (node->older != NULL)
		node->older->newer = node->newer;
	else
		list->oldest = node->newer;

	/* Closes the gap on the newer side. */
	if (node->newer != NULL)
		node->newer->older = node->older;
	else
		list->newest = node->older;

	/* It is in no list now. */
	node->older = NULL;
	node->newer = NULL;
	list->length--;
}

/* Makes a node in the tree the newest one; the top and the dropped keep no order. */
static void
tree_touch(
	struct rf_tree *tree,
	struct rf_node *node)
{
	int out;

	/* The top is in no list. */
	if (node == tree->top)
		return;

	/* A dropped node has no place in the order. */
	out = tree_is_out(tree, node);
	if (out != 0)
		return;

	/* Moves it to the newest end. */
	tree_list_take(&tree->live, node);
	tree_list_add(&tree->live, node);
}

/* Takes one node without children out of the tree, to the list of the dropped. */
static void
tree_detach(
	struct rf_tree *tree,
	struct rf_node *node)
{
	tree_unlink(tree, node);
	tree_list_take(&tree->live, node);
	tree_list_add(&tree->gone, node);
}

/* Drops a node and all below it, the deepest first, without recursion. */
static void
tree_drop_all(
	struct rf_tree *tree,
	struct rf_node *node)
{
	struct rf_node *at;
	struct rf_node *up;

	/* Starts at the node being dropped. */
	at = node;
	for (;;) {
		/* Goes down to a node without children. */
		while (at->first_child != NULL)
			at = at->first_child;

		/* Takes the node out. */
		up = at->parent;
		tree_detach(tree, at);

		/* The node itself was the last one. */
		if (at == node)
			break;

		/* Its folder has one child less; goes on from there. */
		at = up;
	}
}

/* Frees one node that is in no list, releasing the caller's data. */
static void
tree_free(
	struct rf_tree *tree,
	struct rf_node *node)
{
	tree_number_remove(tree, node);

	/* Releases what the caller put on the node. */
	if (node->data != NULL && tree->release != NULL)
		tree->release(node->data);
	free(node->name);
	free(node);
}

/* Tells whether a node was taken out of the tree. */
static int
tree_is_out(
	const struct rf_tree *tree,
	const struct rf_node *node)
{
	/* The top has no folder but is not dropped. */
	if (node == tree->top)
		return 0;

	/* A node in a folder is in the tree. */
	if (node->parent != NULL)
		return 0;

	/* Succeeded: only a dropped node has no folder. */
	return 1;
}

/* Tells whether something holds a node. */
static int
tree_is_held(
	const struct rf_node *node)
{
	/* Open files hold it. */
	if (node->uses != 0)
		return 1;

	/* What is not sent yet holds it. */
	if (node->pinned != 0)
		return 1;

	/* Nothing does. */
	return 0;
}
