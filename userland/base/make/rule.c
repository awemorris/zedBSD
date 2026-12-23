/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The targets and rules of make.
 *
 * A rule names targets and prerequisites; each target is kept once in a
 * hash table and gathers the prerequisites of every rule that names it.
 * The special targets (.PHONY, .SUFFIXES and the others) mark targets
 * instead.  A target with % is a pattern rule.  A static pattern rule
 * gives each target it names prerequisites from its stem, and the
 * targets of a grouped rule, or of a pattern rule with several target
 * patterns, are made together by one run of its recipe.  A target whose
 * name is one or two known suffixes (.c.o, .sh) is a suffix rule, which
 * the implicit search uses as POSIX says: for a target that ends with a
 * suffix, each other suffix in the order of .SUFFIXES.
 *
 * When no rule applies to what is there, the search looks for a chain, as
 * GNU make does: a rule whose missing prerequisites other implicit rules
 * can make.  No rule and no name comes twice on the way from the target to
 * a prerequisite, which ends every chain, and a search tries a bounded
 * number of rules, as rules that lead to one another have more ways
 * through them than can be tried; make says so when that ends the search
 * for a file that is missing.  The files in the middle are
 * intermediate: update.c makes them only for a target that is out of date
 * and removes them at the end.
 */

#include "make.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* How many suffixes .SUFFIXES may hold. */
#define RULE_SUFFIX_MAX 128

/* How many rules that match a name one search for a chain may try. */
#define RULE_CHAIN_TRIES_MAX 4096

/* The special targets that .IGNORE, .SILENT, .POSIX and .NOTPARALLEL set without prerequisites. */
int make_ignore_all;
int make_silent_all;
int make_posix;
int make_not_parallel;

/*
 * The target table, which holds every target until make ends: its hash
 * chains (NULL before the first target), how many chains there are, a power
 * of two, and how many targets.  The chains grow with the targets, so that
 * a makefile of very many finds each as fast as a small one.
 */
static struct target **target_chains;
static size_t target_chain_count;
static size_t target_total;

/* The pattern rules of the makefiles, in the order they were read. */
static struct pattern_rule *pattern_rules;
static struct pattern_rule **pattern_tail = &pattern_rules;

/* The known suffixes (.SUFFIXES), in order; the list owns the strings. */
static char *suffixes[RULE_SUFFIX_MAX];
static size_t suffix_count;

/* Set by .SECONDARY without prerequisites: no intermediate file is removed. */
static int secondary_all;

/* Set by .NOTINTERMEDIATE without prerequisites: no file is intermediate. */
static int not_intermediate_all;

/* The default goal: the first target of the makefiles, or of those after .DEFAULT_GOAL was cleared; NULL before it. */
static char *default_goal;

/* Set while the built-in rules are read: their rules give no default goal and yield to the makefiles'. */
static int reading_builtin;

/*
 * A vpath directive: the files a pattern matches are looked for in its
 * directories, in order.  The list lives until make ends.
 */
struct vpath_entry {
	struct vpath_entry *next;
	char *pattern;			/* as it was written */
	char *text;			/* the pattern without the backslashes that quote a % */
	const char *percent;		/* its % in text, or NULL */
	char **directories;
	size_t count;
};

/* The vpath directives in the order they were read. */
static struct vpath_entry *vpath_entries;

/*
 * One rule of a chain: the name it makes, the pattern rule or the suffix
 * rule that makes it, and what the rule needs, named from the stem.  It
 * owns its strings and lives until the search that found it ends.
 */
struct chain_step {
	struct chain_step *next;	/* the one found before it */
	char *name;
	const struct pattern_rule *rule;	/* the pattern rule, or NULL */
	struct target *suffix_rule;	/* the suffix rule, or NULL */
	char **names;			/* the prerequisites */
	size_t name_count;
	char *stem;
	char *directory;		/* what was set apart from the stem; empty for a suffix rule */
	int mentioned;			/* a makefile or a goal names it, or it was looked at already */
};

/*
 * A search for a chain: the steps it holds now, newest first, how many
 * rules it has tried, and whether it had more to try than it may.
 */
struct chain_search {
	struct chain_step *steps;
	size_t tries;
	int stopped;
};

/*
 * A name between the target of a search and the one being looked at, with
 * the rule tried for it.  It lives on the stack of the call that tries it.
 */
struct chain_link {
	const struct chain_link *outer;
	const char *name;
	const void *rule;		/* its first pattern_rule, or the target of a suffix rule */
};

static size_t hash_name(const char *name);
static void grow_target_table(void);
static long recipe_line(const struct recipe *recipe);
static void choose_default_goal(const char *name);
static int is_special(const char *name);
static void define_special(const char *name, char **prerequisites, size_t prerequisite_count);
static struct target *new_rule_target(const char *name);
static void add_prerequisites(struct target *target, char **names, size_t count, int order_only);
static struct pattern_rule *define_pattern(struct target *holder, const char *pattern, char **prerequisites, size_t count, char **order_only, size_t order_only_count, int double_colon);
static void replace_pattern_rule(const struct pattern_rule *first);
static int same_pattern_rule(const struct pattern_rule *left, const struct pattern_rule *right);
static void forget_suffix_rule(const struct pattern_rule *rule);
static size_t add_pattern_prerequisites(struct pattern_rule *rule, size_t at, char **names, size_t count);
static int try_chain(struct target *target);
static int chain_name(struct chain_search *search, const struct chain_link *outer, const char *name);
static int chain_rules(struct chain_search *search, const struct chain_link *outer, const char *name, int deep);
static int chain_suffix_rules(struct chain_search *search, const struct chain_link *outer, const char *name, int deep);
static int chain_take_step(struct chain_search *search, const struct chain_link *link, struct chain_step *step, int deep);
static int chain_admits(struct chain_search *search, const struct chain_link *outer, const void *rule);
static int has_specific_rule(const char *name);
static void chain_apply(const struct chain_step *step);
static void chain_mark(struct target *target, const struct chain_step *step);
static void chain_drop(struct chain_search *search, const struct chain_step *until);
static void chain_free(struct chain_step *step);
static int try_pattern_rules(struct target *target);
static void use_pattern_rule(struct target *target, const struct pattern_rule *rule, char **names, const char *stem, const char *directory);
static void group_pattern_targets(struct target *target, const struct pattern_rule *rule, char **names, const char *stem, const char *directory);
static int pattern_stem(const char *pattern, const char *percent, const char *name, char **stem, char **directory);
static int static_stem(const char *pattern, const char *percent, const char *name, char **stem);
static char *apply_stem(const char *pattern, const char *percent, const char *stem, const char *directory);
static int try_suffix_rules(struct target *target);
static int use_rule(struct target *target, struct target *rule, const char *prerequisite, const char *stem);
static void prepend_dependency(struct target *target, struct target *prerequisite, int order_only, int wait);
static int ought_to_exist(const char *name);
static int ends_with(const char *name, const char *suffix);
static struct target *suffix_rule(const char *first, const char *second);
static char *search_directory(const char *directory, size_t length, const char *name);
static int vpath_matches(const struct vpath_entry *entry, const char *name);

/*
 * Returns the target of a name, or NULL when no rule or prerequisite
 * named it.  A ./ before the name makes no other target.
 */
struct target *
target_lookup(
	const char *name)
{
	struct target *target;
	size_t chain;
	int compare;

	/* Nothing is named yet. */
	if (target_chain_count == 0)
		return NULL;

	/* The chain of the name. */
	name = make_plain_name(name);
	chain = hash_name(name) & (target_chain_count - 1U);
	for (target = target_chains[chain]; target != NULL; target = target->next) {
		compare = strcmp(target->name, name);
		if (compare == 0)
			return target;
	}

	/* Not named. */
	return NULL;
}

/*
 * Returns the target of a name, entering a new one, without a ./ before
 * the name, when there is none.
 */
struct target *
target_enter(
	const char *name)
{
	struct target *target;
	size_t chain;

	/* An existing target. */
	target = target_lookup(name);
	if (target != NULL)
		return target;

	/* As many chains as targets, at the least. */
	if (target_total == target_chain_count)
		grow_target_table();

	/* A new one at the head of its chain. */
	name = make_plain_name(name);
	chain = hash_name(name) & (target_chain_count - 1U);
	target = new_rule_target(name);
	target->next = target_chains[chain];
	target_chains[chain] = target;
	target_total++;

	/* Succeeded. */
	return target;
}

/*
 * Adds a prerequisite to the end of a target's list.
 */
struct dependency *
target_add_dependency(
	struct target *target,
	struct target *prerequisite,
	int order_only)
{
	struct dependency *dependency;

	/* A new entry at the tail. */
	dependency = make_malloc(sizeof(*dependency));
	dependency->next = NULL;
	dependency->target = prerequisite;
	dependency->order_only = order_only;
	dependency->wait = 0;
	dependency->dropped = 0;
	*target->dependencies_tail = dependency;
	target->dependencies_tail = &dependency->next;

	/* Succeeded: the new entry. */
	return dependency;
}

/*
 * Moves the prerequisites from a point of a target's list to its head,
 * keeping their order.  from is where the list ended before they were
 * added: the target's dependencies field or the next field of an entry.
 */
void
target_put_first(
	struct target *target,
	struct dependency **from)
{
	struct dependency *moved;

	/* They are already first, or none came after the point. */
	if (from == &target->dependencies)
		return;
	moved = *from;
	if (moved == NULL)
		return;

	/* The ones before the point go after the moved ones. */
	*target->dependencies_tail = target->dependencies;
	target->dependencies = moved;
	*from = NULL;
	target->dependencies_tail = from;
}

/*
 * Defines a rule: each target gets the prerequisites (and the order-only
 * ones).  Returns, for each target, what receives the rule's recipe when
 * the rule ends: the target, a rule of a double-colon target, or the
 * holder of a pattern rule.  The caller frees the array.
 */
struct target **
rule_define(
	char **targets,
	size_t target_count,
	char **prerequisites,
	size_t prerequisite_count,
	char **order_only,
	size_t order_only_count,
	int double_colon)
{
	struct target **receivers;
	struct target *target;
	struct target *rule;
	struct pattern_rule *pattern;
	struct pattern_rule *first_pattern;
	size_t index;
	int special;
	char *name;
	const char *percent;
	const char *slash;

	/* One receiver for each target. */
	receivers = make_malloc(target_count * sizeof(*receivers));

	/* Each target, by its kind. */
	first_pattern = NULL;
	for (index = 0; index < target_count; index++) {
		/* A special target marks others; it still receives a recipe (.DEFAULT uses it). */
		special = is_special(targets[index]);
		if (special)
			define_special(targets[index], prerequisites, prerequisite_count);

		/* A target with a % that no backslash quotes is a pattern rule, which knows the first pattern of its rule. */
		name = make_strdup(targets[index]);
		percent = make_unquote_pattern(name);
		if (percent != NULL) {
			free(name);
			rule = new_rule_target(targets[index]);
			pattern = define_pattern(rule, targets[index], prerequisites, prerequisite_count, order_only, order_only_count, double_colon);
			if (first_pattern == NULL)
				first_pattern = pattern;

			/* Its recipe goes to the holder. */
			pattern->first = first_pattern;
			receivers[index] = rule;
			continue;
		}

		/* The target, named as a target now. */
		target = target_enter(name);
		target->is_target = 1;

		/* An ordinary target of the makefiles may be the default goal (a dot only with a slash). */
		slash = strchr(name, '/');
		if (!reading_builtin && !special) {
			if (name[0] != '.' || slash != NULL)
				choose_default_goal(name);
		}

		/* A double-colon rule is a rule of its own under the target. */
		if (double_colon) {
			target->is_double_colon = 1;
			rule = new_rule_target(name);
			free(name);
			rule->is_target = 1;
			rule->double_colon = target->double_colon;
			target->double_colon = rule;
			add_prerequisites(rule, prerequisites, prerequisite_count, 0);
			add_prerequisites(rule, order_only, order_only_count, 1);
			receivers[index] = rule;
			continue;
		}

		/* An ordinary rule adds to the target's prerequisites. */
		free(name);
		add_prerequisites(target, prerequisites, prerequisite_count, 0);
		add_prerequisites(target, order_only, order_only_count, 1);
		receivers[index] = target;
	}

	/* A pattern rule takes the place of one that says the same, or without a recipe cancels it. */
	if (first_pattern != NULL)
		replace_pattern_rule(first_pattern);

	/* Succeeded. */
	return receivers;
}

/*
 * Defines a static pattern rule (targets: target-pattern: prerequisite
 * patterns).  Each target must match the target pattern as a whole; the
 * % of each prerequisite pattern becomes what the % matched, which is
 * also the target's $*.  A target that does not match is warned about
 * and gets nothing from the patterns; its $* is its name.  *firsts receives, for each
 * target, its first ordinary prerequisite from the rule, or NULL: its $<
 * when the rule has a recipe.  Returns the receivers as rule_define()
 * does.  The caller frees both arrays.
 */
struct target **
rule_define_static(
	char **targets,
	size_t target_count,
	const char *pattern,
	char **prerequisites,
	size_t prerequisite_count,
	char **order_only,
	size_t order_only_count,
	int double_colon,
	struct target ***firsts,
	const char *file,
	long line)
{
	struct target **receivers;
	struct target **received;
	char **names;
	const char **percents;
	char *target_pattern;
	char *name;
	char *stem;
	size_t total;
	size_t index;
	size_t word;
	const char *target_percent;
	const char *percent;
	int matched;
	int compare;

	/* The target pattern needs a %. */
	target_pattern = make_strdup(pattern);
	target_percent = make_unquote_pattern(target_pattern);
	if (target_percent == NULL)
		make_file_fatal(file, line, "target pattern contains no '%%'");

	/* The % of each prerequisite pattern, the order-only ones after, whose quoting backslashes go. */
	percents = make_malloc((prerequisite_count + order_only_count + 1U) * sizeof(*percents));
	for (word = 0; word < prerequisite_count; word++)
		percents[word] = make_unquote_pattern(prerequisites[word]);
	for (word = 0; word < order_only_count; word++)
		percents[prerequisite_count + word] = make_unquote_pattern(order_only[word]);

	/* One receiver and one first prerequisite for each target. */
	receivers = make_malloc(target_count * sizeof(*receivers));
	*firsts = make_malloc(target_count * sizeof(**firsts));
	total = prerequisite_count + order_only_count;
	names = make_malloc((total + 1U) * sizeof(*names));
	for (index = 0; index < target_count; index++) {
		(*firsts)[index] = NULL;

		/* The targets may not be patterns. */
		name = make_strdup(targets[index]);
		percent = make_unquote_pattern(name);
		if (percent != NULL)
			make_file_fatal(file, line, "mixed implicit and static pattern rules");

		/* One that does not match is only named. */
		matched = static_stem(target_pattern, target_percent, name, &stem);
		if (!matched) {
			fflush(stdout);
			fprintf(stderr, "%s:%ld: target '%s' doesn't match the target pattern\n", file, line, name);
			received = rule_define(&targets[index], 1, NULL, 0, NULL, 0, double_colon);
			receivers[index] = received[0];
			free(received);

			/* Its $* is its whole name, as GNU make has it. */
			free(receivers[index]->stem);
			receivers[index]->stem = name;
			continue;
		}

		/* The prerequisites named from the stem, the order-only ones after. */
		free(name);
		for (word = 0; word < prerequisite_count; word++)
			names[word] = apply_stem(prerequisites[word], percents[word], stem, "");
		for (word = 0; word < order_only_count; word++)
			names[prerequisite_count + word] = apply_stem(order_only[word], percents[prerequisite_count + word], stem, "");
		received = rule_define(&targets[index], 1, names, prerequisite_count, names + prerequisite_count, order_only_count, double_colon);
		receivers[index] = received[0];
		free(received);

		/* The stem is $*, and the first ordinary prerequisite (not .WAIT) is $<. */
		free(receivers[index]->stem);
		receivers[index]->stem = stem;
		for (word = 0; word < prerequisite_count; word++) {
			compare = strcmp(names[word], ".WAIT");
			if (compare != 0) {
				(*firsts)[index] = target_lookup(names[word]);
				break;
			}
		}

		/* The names are done with. */
		for (word = 0; word < total; word++)
			free(names[word]);
	}

	/* Succeeded. */
	free(names);
	free(percents);
	free(target_pattern);
	return receivers;
}

/*
 * Makes the targets of a grouped rule (targets &: ...) one group, so
 * that one run of the recipe makes them all.  A target that was in an
 * earlier group is in this one now.
 */
void
rule_group(
	struct target **targets,
	size_t count)
{
	struct target_group *group;
	size_t index;

	/* A single target is a group by itself. */
	if (count < 2)
		return;

	/* The members, and each one knows its group. */
	group = make_malloc(sizeof(*group));
	group->members = make_malloc(count * sizeof(*group->members));
	group->count = count;
	group->by_pattern = 0;
	for (index = 0; index < count; index++) {
		group->members[index] = targets[index];
		targets[index]->group = group;
	}
}

/*
 * Gives the recipe of a rule that has ended to the targets that receive
 * it.  An empty recipe (no lines and no ;) changes nothing.  A later
 * recipe replaces an earlier one, with a warning at the line of each unless
 * the earlier was built in.  A target named twice in the rule is reported
 * at the rule's line instead.
 */
void
rule_set_recipe(
	struct target **targets,
	size_t count,
	struct recipe *recipe)
{
	const struct recipe *old;
	size_t index;
	int present;
	int old_present;

	/* A rule without a recipe only added prerequisites. */
	present = 0;
	if (recipe->count > 0 || recipe->semicolon)
		present = 1;
	if (!present)
		return;

	/* Each target takes it. */
	for (index = 0; index < count; index++) {
		/* Named twice in the rule: it has this recipe already; GNU make only says so. */
		if (targets[index]->recipe == recipe) {
			fflush(stdout);
			fprintf(stderr, "%s:%ld: target '%s' given more than once in the same rule\n", recipe->file, recipe->line, targets[index]->name);
			continue;
		}

		old_present = target_has_recipe(targets[index]);
		if (old_present && !targets[index]->builtin && !targets[index]->is_double_colon) {
			old = targets[index]->recipe;
			fflush(stdout);
			fprintf(stderr, "%s:%ld: warning: overriding recipe for target '%s'\n", recipe->file, recipe_line(recipe), targets[index]->name);
			fprintf(stderr, "%s:%ld: warning: ignoring old recipe for target '%s'\n", old->file, recipe_line(old), targets[index]->name);
		}

		/* The target takes the recipe. */
		targets[index]->recipe = recipe;
		targets[index]->builtin = reading_builtin;
	}
}

/*
 * Reports whether a target has a recipe (possibly an empty one given
 * after ;).
 */
int
target_has_recipe(
	const struct target *target)
{
	/* No recipe at all. */
	if (target->recipe == NULL)
		return 0;

	/* Succeeded: lines, or an explicit empty recipe. */
	if (target->recipe->count > 0 || target->recipe->semicolon)
		return 1;
	return 0;
}

/*
 * Returns a new, empty recipe that starts at a line of a makefile.
 */
struct recipe *
recipe_new(
	const char *file,
	long line)
{
	struct recipe *recipe;

	/* No lines yet. */
	recipe = make_malloc(sizeof(*recipe));
	memset(recipe, 0, sizeof(*recipe));
	recipe->file = make_strdup(file);
	recipe->line = line;

	/* Succeeded. */
	return recipe;
}

/*
 * Adds a line, and the makefile line it came from, to a recipe.
 */
void
recipe_add_line(
	struct recipe *recipe,
	const char *text,
	size_t length,
	long line)
{
	/* Room for one more, doubling. */
	if (recipe->count == recipe->capacity) {
		recipe->capacity = recipe->capacity * 2U + 4U;
		recipe->lines = make_realloc(recipe->lines, recipe->capacity * sizeof(*recipe->lines));
		recipe->line_numbers = make_realloc(recipe->line_numbers, recipe->capacity * sizeof(*recipe->line_numbers));
	}

	/* The line. */
	recipe->lines[recipe->count] = make_strndup(text, length);
	recipe->line_numbers[recipe->count] = line;
	recipe->count++;
}

/*
 * Marks the rules that follow as built in, or as the makefiles' own.
 */
void
rule_set_reading_builtin(
	int builtin)
{
	/* rule_define() and rule_set_recipe() read it. */
	reading_builtin = builtin;
}

/*
 * Takes the recipes of the built-in rules away again, for a -r that was
 * read after them.  A rule without a recipe is not used; the suffixes stay.
 */
void
rule_forget_builtin(
	void)
{
	struct target *target;
	size_t chain;

	/* Each target whose recipe is built in. */
	for (chain = 0; chain < target_chain_count; chain++) {
		for (target = target_chains[chain]; target != NULL; target = target->next) {
			if (!target->builtin)
				continue;
			target->recipe = NULL;
			target->builtin = 0;
		}
	}
}

/*
 * Finishes the rules after every makefile is read.  Nothing is left to
 * do: suffix rules are found when they are needed, against the final
 * .SUFFIXES.
 */
void
rule_finish_reading(
	void)
{
	/* The rules are complete as read. */
}

/*
 * Returns the default goal: the first ordinary target of the makefiles, or
 * the first since a makefile cleared .DEFAULT_GOAL; NULL when there is none.
 */
const char *
rule_default_goal(
	void)
{
	/* What choose_default_goal() recorded. */
	return default_goal;
}

/*
 * Returns the recipe of .DEFAULT, for a target that has no rule, or NULL.
 */
struct recipe *
rule_default_recipe(
	void)
{
	struct target *special;
	int present;

	/* .DEFAULT must have been given a recipe. */
	special = target_lookup(".DEFAULT");
	if (special == NULL)
		return NULL;
	present = target_has_recipe(special);
	if (!present)
		return NULL;

	/* Succeeded. */
	return special->recipe;
}

/*
 * Looks for an implicit rule to make a target that has no recipe: the
 * pattern rules first, then the suffix rules, then a chain of either.  On
 * success the target gets the recipe, the stem ($*) and the new
 * prerequisite ($<) first among its prerequisites; returns 1.  Returns 0
 * when no rule applies.
 */
int
rule_find_implicit(
	struct target *target)
{
	int found;

	/* A pattern rule of the makefiles. */
	found = try_pattern_rules(target);
	if (found)
		return 1;

	/* A suffix rule. */
	found = try_suffix_rules(target);
	if (found)
		return 1;

	/* A rule whose prerequisites other rules can make. */
	found = try_chain(target);
	if (found)
		return 1;

	/* None applies. */
	return 0;
}

/*
 * Assigns a variable of some targets' own.  A += on a target that has no
 * value of its own adds, when it is used, to the value the target
 * inherits.  export is 1 or -1 for a variable that export or unexport marks,
 * or 0.
 */
void
rule_define_variable(
	char **targets,
	size_t target_count,
	const char *name,
	const char *value,
	enum assign_kind kind,
	enum variable_origin origin,
	int export,
	int private_word,
	const struct expansion *context)
{
	struct variable_scope own;
	struct target *target;
	struct variable *variable;
	char *target_name;
	size_t index;
	size_t length;

	/* Each target, with a table of its own. */
	length = strlen(name);
	for (index = 0; index < target_count; index++) {
		target_name = make_strdup(targets[index]);
		(void)make_unquote_pattern(target_name);
		target = target_enter(target_name);
		free(target_name);
		if (target->variables == NULL)
			target->variables = variable_new_set();

		/* += with nothing of its own marks the variable to add to the inherited one. */
		variable = NULL;
		if (kind == ASSIGN_APPEND) {
			own.set = target->variables;
			own.parent = NULL;
			own.of_function = 0;
			variable = variable_lookup(&own, name, length);
			if (variable == NULL) {
				variable = variable_set_value(target->variables, name, value, FLAVOR_RECURSIVE, origin);
				variable->append = 1;
				variable->export_state = export;
				if (private_word)
					variable_set_private(target->variables, name, origin);
				continue;
			}
		}

		/* Any other assignment in the target's table. */
		variable_assign(target->variables, name, value, kind, origin, context);
		if (export != 0)
			variable_set_export(target->variables, name, export);

		/* private keeps it from what the target needs. */
		if (private_word)
			variable_set_private(target->variables, name, origin);
	}
}

/*
 * Carries out a vpath directive: with directories, adds them for the
 * pattern; without, forgets the pattern (or, with no pattern, every
 * pattern).  As the names of targets have no ./ before them, the pattern
 * loses its own.
 */
void
rule_vpath_set(
	const char *pattern,
	char **directories,
	size_t count)
{
	struct vpath_entry **link;
	struct vpath_entry *entry;
	size_t index;
	int compare;

	/* The pattern as the names it is for are written. */
	if (pattern != NULL)
		pattern = make_plain_name(pattern);

	/* Forgetting: every entry, or those of the pattern. */
	if (count == 0) {
		link = &vpath_entries;
		while (*link != NULL) {
			entry = *link;
			compare = 0;
			if (pattern != NULL)
				compare = strcmp(entry->pattern, pattern);
			if (compare != 0) {
				link = &entry->next;
				continue;
			}

			/* The entry is taken out and freed. */
			*link = entry->next;
			for (index = 0; index < entry->count; index++)
				free(entry->directories[index]);
			free(entry->directories);
			free(entry->pattern);
			free(entry->text);
			free(entry);
		}

		/* The patterns are forgotten. */
		return;
	}

	/* A new entry at the end of the list. */
	entry = make_malloc(sizeof(*entry));
	entry->next = NULL;
	entry->pattern = make_strdup(pattern);
	entry->text = make_strdup(pattern);
	entry->percent = make_unquote_pattern(entry->text);
	entry->directories = make_malloc(count * sizeof(*entry->directories));
	for (index = 0; index < count; index++)
		entry->directories[index] = make_strdup(directories[index]);
	entry->count = count;
	for (link = &vpath_entries; *link != NULL; link = &(*link)->next)
		continue;
	*link = entry;
}

/*
 * Looks for a file that is not where its name says in the vpath
 * directories whose pattern matches it, then in $(VPATH).  Returns the
 * allocated path where it is, or NULL.  An absolute name is not looked
 * for.
 */
char *
rule_vpath_search(
	const char *name)
{
	struct vpath_entry *entry;
	struct variable *vpath;
	struct expansion context;
	const char *cursor;
	const char *start;
	char *directories;
	char *found;
	size_t index;
	int matched;

	/* An absolute name is where it says. */
	if (name[0] == '/')
		return NULL;

	/* The vpath directives whose pattern matches, in order. */
	for (entry = vpath_entries; entry != NULL; entry = entry->next) {
		matched = vpath_matches(entry, name);
		if (!matched)
			continue;
		for (index = 0; index < entry->count; index++) {
			found = search_directory(entry->directories[index], strlen(entry->directories[index]), name);
			if (found != NULL)
				return found;
		}
	}

	/* $(VPATH): directories separated by : or blanks.  Its value may assign to it. */
	vpath = variable_lookup(&make_global_scope, "VPATH", 5);
	if (vpath == NULL)
		return NULL;
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = NULL;
	context.line = 0;
	directories = expand(&context, "$(VPATH)");
	cursor = directories;
	found = NULL;
	while (*cursor != '\0' && found == NULL) {
		while (*cursor == ':' || *cursor == ' ' || *cursor == '\t')
			cursor++;
		start = cursor;
		while (*cursor != '\0' && *cursor != ':' && *cursor != ' ' && *cursor != '\t')
			cursor++;
		if (cursor > start)
			found = search_directory(start, (size_t)(cursor - start), name);
	}

	/* The directories are done with. */
	free(directories);

	/* Succeeded or not: where it was found. */
	return found;
}

/* Returns the hash of a target's name, whose low bits choose its chain. */
static size_t
hash_name(
	const char *name)
{
	size_t hash;
	const char *cursor;

	/* A multiplicative hash of the bytes. */
	hash = 5381U;
	for (cursor = name; *cursor != '\0'; cursor++)
		hash = hash * 33U + (unsigned char)*cursor;

	/* Succeeded. */
	return hash;
}

/* Gives the target table its first chains, or twice as many, each target in its new one. */
static void
grow_target_table(
	void)
{
	struct target **grown;
	struct target *target;
	struct target *next;
	size_t count;
	size_t index;
	size_t chain;

	/* The new chains, all empty. */
	count = target_chain_count * 2U;
	if (count == 0)
		count = MAKE_HASH_SIZE;
	grown = make_malloc(count * sizeof(*grown));
	for (index = 0; index < count; index++)
		grown[index] = NULL;

	/* Each target goes over. */
	for (index = 0; index < target_chain_count; index++) {
		for (target = target_chains[index]; target != NULL; target = next) {
			next = target->next;
			chain = hash_name(target->name) & (count - 1U);
			target->next = grown[chain];
			grown[chain] = target;
		}
	}

	/* The table is the new one. */
	free(target_chains);
	target_chains = grown;
	target_chain_count = count;
}

/* Returns the makefile line of a recipe: its first line, or its rule's when it has none. */
static long
recipe_line(
	const struct recipe *recipe)
{
	/* A recipe of nothing after a ;. */
	if (recipe->count == 0)
		return recipe->line;

	/* Succeeded: the first line. */
	return recipe->line_numbers[0];
}

/*
 * Makes a target that a rule names the default goal when there is none yet,
 * or when a makefile has cleared .DEFAULT_GOAL to have the next one chosen.
 * .DEFAULT_GOAL tells a makefile the name, unless one gave it another.
 */
static void
choose_default_goal(
	const char *name)
{
	struct variable *variable;
	int cleared;

	/* A variable that is not there, or that a makefile left empty, takes the name. */
	variable = variable_lookup(&make_global_scope, ".DEFAULT_GOAL", 13);
	cleared = 0;
	if (variable == NULL)
		cleared = 1;
	if (variable != NULL && variable->value[0] == '\0' && variable->origin <= ORIGIN_FILE)
		cleared = 1;

	/* An earlier target is the goal, and nothing cleared it. */
	if (default_goal != NULL && !cleared)
		return;

	/* This target is the goal. */
	free(default_goal);
	default_goal = make_strdup(name);
	if (cleared)
		variable_set_value(&make_global_variables, ".DEFAULT_GOAL", name, FLAVOR_SIMPLE, ORIGIN_FILE);
}

/* Reports whether a name is a special target, which is not a goal. */
static int
is_special(
	const char *name)
{
	static const char *const names[] = {
		".PHONY", ".SUFFIXES", ".DEFAULT", ".PRECIOUS", ".IGNORE", ".SILENT",
		".POSIX", ".NOTPARALLEL", ".MAKE", ".NOEXPORT", ".INTERMEDIATE",
		".SECONDARY", ".DELETE_ON_ERROR", ".EXPORT_ALL_VARIABLES",
		".LOW_RESOLUTION_TIME", ".ONESHELL", ".WAIT", ".NOTINTERMEDIATE"
	};
	size_t index;
	int compare;

	/* One of the names. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		compare = strcmp(name, names[index]);
		if (compare == 0)
			return 1;
	}

	/* Not special. */
	return 0;
}

/*
 * Carries out a special target: .PHONY, .PRECIOUS, .IGNORE and .SILENT
 * mark their prerequisites (.IGNORE and .SILENT alone mark everything),
 * .SUFFIXES adds suffixes (alone, clears them), .POSIX and
 * .EXPORT_ALL_VARIABLES set a mode, and .NOTPARALLEL makes recipes run
 * one at a time (with prerequisites, only those targets' prerequisites
 * are made one at a time).  .INTERMEDIATE, .SECONDARY and .NOTINTERMEDIATE
 * decide about the files in the middle of a chain of implicit rules: one
 * that .NOTINTERMEDIATE names is not intermediate, as any file a makefile
 * names.  The others are accepted and do nothing more.
 */
static void
define_special(
	const char *name,
	char **prerequisites,
	size_t prerequisite_count)
{
	struct target *target;
	size_t index;
	int compare;

	/* .SUFFIXES: alone it empties the list; otherwise it adds to it. */
	compare = strcmp(name, ".SUFFIXES");
	if (compare == 0) {
		if (prerequisite_count == 0) {
			for (index = 0; index < suffix_count; index++)
				free(suffixes[index]);
			suffix_count = 0;
			return;
		}

		/* Otherwise each suffix is added at the end. */
		for (index = 0; index < prerequisite_count && suffix_count < RULE_SUFFIX_MAX; index++) {
			suffixes[suffix_count] = make_strdup(prerequisites[index]);
			suffix_count++;
		}

		/* The suffixes are added. */
		return;
	}

	/* The modes. */
	compare = strcmp(name, ".POSIX");
	if (compare == 0) {
		make_posix = 1;
		return;
	}

	/* .EXPORT_ALL_VARIABLES. */
	compare = strcmp(name, ".EXPORT_ALL_VARIABLES");
	if (compare == 0) {
		variable_export_all();
		return;
	}

	/* .NOTPARALLEL alone makes the whole run serial. */
	compare = strcmp(name, ".NOTPARALLEL");
	if (compare == 0 && prerequisite_count == 0) {
		make_not_parallel = 1;
		return;
	}

	/* .IGNORE and .SILENT without prerequisites cover every target. */
	compare = strcmp(name, ".IGNORE");
	if (compare == 0 && prerequisite_count == 0)
		make_ignore_all = 1;
	compare = strcmp(name, ".SILENT");
	if (compare == 0 && prerequisite_count == 0)
		make_silent_all = 1;

	/* .SECONDARY and .NOTINTERMEDIATE without prerequisites cover every intermediate file. */
	compare = strcmp(name, ".SECONDARY");
	if (compare == 0 && prerequisite_count == 0)
		secondary_all = 1;
	compare = strcmp(name, ".NOTINTERMEDIATE");
	if (compare == 0 && prerequisite_count == 0)
		not_intermediate_all = 1;

	/* The marks on each prerequisite. */
	for (index = 0; index < prerequisite_count; index++) {
		target = target_enter(prerequisites[index]);
		compare = strcmp(name, ".INTERMEDIATE");
		if (compare == 0)
			target->named_intermediate = 1;
		compare = strcmp(name, ".SECONDARY");
		if (compare == 0)
			target->named_secondary = 1;
		compare = strcmp(name, ".NOTINTERMEDIATE");
		if (compare == 0)
			target->not_intermediate = 1;
		compare = strcmp(name, ".PHONY");
		if (compare == 0)
			target->phony = 1;
		compare = strcmp(name, ".PRECIOUS");
		if (compare == 0)
			target->precious = 1;
		compare = strcmp(name, ".IGNORE");
		if (compare == 0)
			target->ignore_errors = 1;
		compare = strcmp(name, ".SILENT");
		if (compare == 0)
			target->silent = 1;
		compare = strcmp(name, ".NOTPARALLEL");
		if (compare == 0)
			target->not_parallel = 1;
	}
}

/* Returns a new target that is in no table (a rule of a double-colon target, or a pattern rule's holder). */
static struct target *
new_rule_target(
	const char *name)
{
	struct target *target;

	/* Nothing known yet. */
	target = make_malloc(sizeof(*target));
	memset(target, 0, sizeof(*target));
	target->name = make_strdup(name);
	target->dependencies_tail = &target->dependencies;

	/* Succeeded. */
	return target;
}

/*
 * Adds the named prerequisites to a target, entering each as a target.
 * .WAIT among them is not a prerequisite: it marks the next one to wait
 * for those before it.
 */
static void
add_prerequisites(
	struct target *target,
	char **names,
	size_t count,
	int order_only)
{
	struct dependency *dependency;
	struct target *prerequisite;
	size_t index;
	int wait;
	int compare;

	/* Each name, in order. */
	wait = 0;
	for (index = 0; index < count; index++) {
		compare = strcmp(names[index], ".WAIT");
		if (compare == 0) {
			wait = 1;
			continue;
		}

		/* The prerequisite, carrying a .WAIT that came before it. */
		prerequisite = target_enter(names[index]);
		dependency = target_add_dependency(target, prerequisite, order_only);
		dependency->wait = wait;
		wait = 0;
	}
}

/*
 * Adds a pattern rule, whose recipe will go to its holder, and returns
 * it.  The order-only prerequisites are kept after the ordinary ones.
 */
static struct pattern_rule *
define_pattern(
	struct target *holder,
	const char *pattern,
	char **prerequisites,
	size_t count,
	char **order_only,
	size_t order_only_count,
	int double_colon)
{
	struct pattern_rule *rule;

	/* The patterns, copied, and which of them .WAIT stood before. */
	rule = make_malloc(sizeof(*rule));
	memset(rule, 0, sizeof(*rule));
	rule->target_pattern = make_strdup(pattern);
	rule->target_percent = make_unquote_pattern(rule->target_pattern);
	rule->prerequisites = make_malloc((count + order_only_count + 1U) * sizeof(*rule->prerequisites));
	rule->percents = make_malloc((count + order_only_count + 1U) * sizeof(*rule->percents));
	rule->waits = make_malloc((count + order_only_count + 1U) * sizeof(*rule->waits));
	rule->prerequisite_count = add_pattern_prerequisites(rule, 0, prerequisites, count);
	rule->order_only_count = add_pattern_prerequisites(rule, rule->prerequisite_count, order_only, order_only_count);
	rule->holder = holder;
	rule->terminal = double_colon;

	/* The rule joins the list. */
	*pattern_tail = rule;
	pattern_tail = &rule->next;

	/* Succeeded: the new rule. */
	return rule;
}

/*
 * Takes out of the list the pattern rule before a new one, the last read,
 * that has the same target patterns and the same prerequisites, and the
 * built-in suffix rule that stands for it.  first is the first pattern of
 * the new rule.
 */
static void
replace_pattern_rule(
	const struct pattern_rule *first)
{
	struct pattern_rule **link;
	struct pattern_rule *rule;
	int same;

	/* The suffix rule. */
	forget_suffix_rule(first);

	/* Each rule before it, by its first pattern; there is one at the most. */
	for (link = &pattern_rules; *link != first; link = &(*link)->next) {
		rule = *link;
		if (rule->first != rule)
			continue;
		same = same_pattern_rule(rule, first);
		if (!same)
			continue;

		/* All its patterns go; what a chain or a target took from them stays allocated. */
		while (rule != first && rule->first == *link)
			rule = rule->next;
		*link = rule;
		break;
	}
}

/* Reports whether two pattern rules, given by their first patterns, have the same patterns and prerequisites. */
static int
same_pattern_rule(
	const struct pattern_rule *left,
	const struct pattern_rule *right)
{
	const struct pattern_rule *left_first;
	const struct pattern_rule *right_first;
	size_t index;
	size_t count;
	int compare;

	/* As many prerequisites of each kind. */
	if (left->prerequisite_count != right->prerequisite_count)
		return 0;
	if (left->order_only_count != right->order_only_count)
		return 0;

	/* The same ones; each pattern of a rule has them. */
	count = left->prerequisite_count + left->order_only_count;
	for (index = 0; index < count; index++) {
		compare = strcmp(left->prerequisites[index], right->prerequisites[index]);
		if (compare != 0)
			return 0;
		if (left->percents[index] == NULL && right->percents[index] != NULL)
			return 0;
		if (left->percents[index] != NULL && right->percents[index] == NULL)
			return 0;
	}

	/* The same target patterns in the same order. */
	left_first = left;
	right_first = right;
	while (left != NULL && left->first == left_first) {
		if (right == NULL || right->first != right_first)
			return 0;
		compare = strcmp(left->target_pattern, right->target_pattern);
		if (compare != 0)
			return 0;
		left = left->next;
		right = right->next;
	}

	/* The other one has no more. */
	if (right != NULL && right->first == right_first)
		return 0;

	/* Succeeded: they say the same. */
	return 1;
}

/* Takes the recipe of the built-in suffix rule (.c.o) that a pattern rule (%.o: %.c) stands for, if there is one. */
static void
forget_suffix_rule(
	const struct pattern_rule *rule)
{
	struct target *built_in;
	struct buffer name;

	/* One pattern and one prerequisite that start with their %. */
	if (rule->next != NULL || rule->prerequisite_count != 1 || rule->order_only_count != 0)
		return;
	if (rule->target_percent != rule->target_pattern || rule->percents[0] != rule->prerequisites[0])
		return;

	/* The suffix rule is the two suffixes together. */
	memset(&name, 0, sizeof(name));
	buffer_add_string(&name, rule->prerequisites[0] + 1);
	buffer_add_string(&name, rule->target_pattern + 1);
	built_in = target_lookup(name.text);
	free(name.text);

	/* Only a built-in one goes. */
	if (built_in == NULL || !built_in->builtin)
		return;
	built_in->recipe = NULL;
	built_in->builtin = 0;
}

/*
 * Copies prerequisite patterns into a pattern rule from an index on, and
 * returns how many they are.  As in add_prerequisites(), .WAIT among them
 * is not one: it marks the next to wait for those before it.
 */
static size_t
add_pattern_prerequisites(
	struct pattern_rule *rule,
	size_t at,
	char **names,
	size_t count)
{
	char *pattern;
	size_t index;
	size_t added;
	int wait;
	int compare;

	/* Each name, in order. */
	added = 0;
	wait = 0;
	for (index = 0; index < count; index++) {
		compare = strcmp(names[index], ".WAIT");
		if (compare == 0) {
			wait = 1;
			continue;
		}

		/* The pattern, carrying a .WAIT that came before it. */
		pattern = make_strdup(names[index]);
		rule->percents[at + added] = make_unquote_pattern(pattern);
		rule->prerequisites[at + added] = pattern;
		rule->waits[at + added] = wait;
		wait = 0;
		added++;
	}

	/* Succeeded: the patterns without .WAIT. */
	return added;
}

/*
 * Looks for a chain of implicit rules that ends with a target, and gives
 * each name of it the rule found for it; returns 0 when there is none.
 */
static int
try_chain(
	struct target *target)
{
	struct chain_search search;
	struct chain_step *step;
	struct target *named;
	int found;

	/* The rules that make it, whose prerequisites may be made too. */
	search.steps = NULL;
	search.tries = 0;
	search.stopped = 0;
	found = chain_rules(&search, NULL, target->name, 1);

	/* A missing file that a longer search might have found a chain for. */
	if (!found && search.stopped && !target->exists)
		make_message("The search for a chain of implicit rules for '%s' stopped after %d rules", target->name, RULE_CHAIN_TRIES_MAX);

	/* Which names were known before the chain gives them to the table. */
	for (step = search.steps; step != NULL; step = step->next) {
		named = target_lookup(step->name);
		step->mentioned = 0;
		if (named != NULL)
			step->mentioned = 1;
	}

	/* Each takes its rule. */
	for (step = search.steps; step != NULL; step = step->next)
		chain_apply(step);

	/* The steps are done with. */
	chain_drop(&search, NULL);

	/* Reports whether there was a chain. */
	return found;
}

/*
 * Reports whether a prerequisite is there, ought to be, or can be made by
 * implicit rules; the steps that make it join the search.  A name on the
 * way to it would need itself.
 */
static int
chain_name(
	struct chain_search *search,
	const struct chain_link *outer,
	const char *name)
{
	const struct chain_link *link;
	const struct chain_step *step;
	int compare;
	int exists;
	int found;

	/* A name on the way to it. */
	for (link = outer; link != NULL; link = link->outer) {
		compare = strcmp(link->name, name);
		if (compare == 0)
			return 0;
	}

	/* One that is there or that some rule names. */
	exists = ought_to_exist(name);
	if (exists)
		return 1;

	/* One that the chain makes already. */
	for (step = search->steps; step != NULL; step = step->next) {
		compare = strcmp(step->name, name);
		if (compare == 0)
			return 1;
	}

	/* A rule whose prerequisites are there comes before a longer chain. */
	found = chain_rules(search, outer, name, 0);
	if (!found)
		found = chain_rules(search, outer, name, 1);

	/* Reports whether one was found. */
	return found;
}

/*
 * Tries the pattern rules, then the suffix rules, for a name: with deep
 * set, prerequisites that are missing may be made by other rules.  outer
 * is the way from the target to the name, NULL for the target itself.
 * Returns 1 with the rule and what it needs added to the search, or 0.
 */
static int
chain_rules(
	struct chain_search *search,
	const struct chain_link *outer,
	const char *name,
	int deep)
{
	struct pattern_rule *rule;
	struct chain_step *step;
	struct chain_link link;
	char *stem;
	char *directory;
	size_t index;
	int compare;
	int present;
	int specific;
	int matched;
	int admitted;
	int found;

	/* Whether a rule for just any name may be used: not in the middle, nor for a name others are for. */
	specific = 1;
	if (outer == NULL)
		specific = has_specific_rule(name);

	/* Each pattern rule in the order it was read. */
	for (rule = pattern_rules; rule != NULL; rule = rule->next) {
		present = target_has_recipe(rule->holder);
		if (!present)
			continue;
		compare = strcmp(rule->target_pattern, "%");
		if (compare == 0 && specific && !rule->terminal)
			continue;
		matched = pattern_stem(rule->target_pattern, rule->target_percent, name, &stem, &directory);
		if (!matched)
			continue;

		/* The step of the rule, with its prerequisites named from the stem. */
		step = make_malloc(sizeof(*step));
		memset(step, 0, sizeof(*step));
		step->name = make_strdup(name);
		step->rule = rule;
		step->stem = stem;
		step->directory = directory;
		step->name_count = rule->prerequisite_count + rule->order_only_count;
		step->names = make_malloc((step->name_count + 1U) * sizeof(*step->names));
		for (index = 0; index < step->name_count; index++)
			step->names[index] = apply_stem(rule->prerequisites[index], rule->percents[index], stem, directory);

		/* It is a link of the chain when all of them can be had; what a :: rule needs must be there. */
		link.outer = outer;
		link.name = name;
		link.rule = rule->first;
		found = 0;
		admitted = chain_admits(search, outer, link.rule);
		if (admitted)
			found = chain_take_step(search, &link, step, deep && !rule->terminal);
		if (found)
			return 1;
		chain_free(step);
	}

	/* The suffix rules. */
	found = chain_suffix_rules(search, outer, name, deep);
	return found;
}

/*
 * Does for the suffix rules what chain_rules() does for the pattern rules,
 * in the order of try_suffix_rules().  A single-suffix rule is one for any
 * name.
 */
static int
chain_suffix_rules(
	struct chain_search *search,
	const struct chain_link *outer,
	const char *name,
	int deep)
{
	struct chain_step *step;
	struct chain_link link;
	struct target *rule;
	struct buffer prerequisite;
	const char *suffix;
	size_t length;
	size_t target_suffix;
	size_t source;
	int ends;
	int admitted;
	int found;

	/* The suffixes the name may end with, then, for the target itself, none. */
	for (target_suffix = 0; target_suffix <= suffix_count; target_suffix++) {
		suffix = "";
		ends = 1;
		if (target_suffix < suffix_count) {
			suffix = suffixes[target_suffix];
			ends = ends_with(name, suffix);
		} else if (outer != NULL) {
			ends = 0;
		} else {
			found = has_specific_rule(name);
			ends = !found;
		}

		/* Another suffix, or a rule that does not apply. */
		if (!ends)
			continue;

		/* Each source suffix in order. */
		length = strlen(name) - strlen(suffix);
		for (source = 0; source < suffix_count; source++) {
			rule = suffix_rule(suffixes[source], suffix);
			if (rule == NULL)
				continue;

			/* The step of the rule, with its one prerequisite. */
			step = make_malloc(sizeof(*step));
			memset(step, 0, sizeof(*step));
			step->name = make_strdup(name);
			step->suffix_rule = rule;
			step->stem = make_strndup(name, length);
			step->directory = make_strdup("");
			memset(&prerequisite, 0, sizeof(prerequisite));
			buffer_add_string(&prerequisite, step->stem);
			buffer_add_string(&prerequisite, suffixes[source]);
			step->names = make_malloc(sizeof(*step->names));
			step->names[0] = buffer_finish(&prerequisite);
			step->name_count = 1;

			/* It is a link of the chain when that can be had. */
			link.outer = outer;
			link.name = name;
			link.rule = rule;
			found = 0;
			admitted = chain_admits(search, outer, link.rule);
			if (admitted)
				found = chain_take_step(search, &link, step, deep);
			if (found)
				return 1;
			chain_free(step);
		}
	}

	/* None applies. */
	return 0;
}

/*
 * Adds a step to the search when each of its prerequisites can be had:
 * with deep set by other rules too.  Returns 0, with the search as it was
 * and the step still the caller's, when one cannot.
 */
static int
chain_take_step(
	struct chain_search *search,
	const struct chain_link *link,
	struct chain_step *step,
	int deep)
{
	const struct chain_link *outer;
	const struct chain_step *before;
	size_t index;
	int compare;
	int found;

	/* Each prerequisite; the steps of those before one that fails go again. */
	before = search->steps;
	for (index = 0; index < step->name_count; index++) {
		if (deep) {
			found = chain_name(search, link, step->names[index]);
		} else {
			found = ought_to_exist(step->names[index]);

			/* One that is there but on the way to the name would close a loop. */
			for (outer = link; outer != NULL; outer = outer->outer) {
				compare = strcmp(outer->name, step->names[index]);
				if (compare == 0)
					found = 0;
			}
		}

		/* One that cannot be had. */
		if (!found) {
			chain_drop(search, before);
			return 0;
		}
	}

	/* Succeeded: the step comes after those it needs. */
	step->next = search->steps;
	search->steps = step;
	return 1;
}

/*
 * Reports whether a rule may be tried: it is not on the way to the name
 * already, and the search has not tried too many.
 */
static int
chain_admits(
	struct chain_search *search,
	const struct chain_link *outer,
	const void *rule)
{
	const struct chain_link *link;

	/* The bound of the whole search. */
	if (search->tries == RULE_CHAIN_TRIES_MAX) {
		search->stopped = 1;
		return 0;
	}

	/* One more tried. */
	search->tries++;

	/* A rule comes once on the way. */
	for (link = outer; link != NULL; link = link->outer) {
		if (link->rule == rule)
			return 0;
	}

	/* Succeeded. */
	return 1;
}

/*
 * Reports whether the name of a target is one that rules are for: it ends
 * with a known suffix, or matches a target pattern that is more than %.  A
 * rule for any name does not make it through a chain.
 */
static int
has_specific_rule(
	const char *name)
{
	const struct pattern_rule *rule;
	char *stem;
	char *directory;
	size_t index;
	int compare;
	int present;
	int matched;
	int ends;

	/* A known suffix. */
	for (index = 0; index < suffix_count; index++) {
		ends = ends_with(name, suffixes[index]);
		if (ends)
			return 1;
	}

	/* A pattern rule with a recipe. */
	for (rule = pattern_rules; rule != NULL; rule = rule->next) {
		present = target_has_recipe(rule->holder);
		compare = strcmp(rule->target_pattern, "%");
		if (!present || compare == 0)
			continue;
		matched = pattern_stem(rule->target_pattern, rule->target_percent, name, &stem, &directory);
		if (!matched)
			continue;
		free(stem);
		free(directory);
		return 1;
	}

	/* None is for it. */
	return 0;
}

/* Gives the name of a step the rule that was found for it, unless it is made another way by now. */
static void
chain_apply(
	const struct chain_step *step)
{
	struct target *target;
	int present;

	/* One that has a recipe, or that was looked at in vain before the target, stays as it is. */
	target = target_enter(step->name);
	present = target_has_recipe(target);
	if (present || target->phony || target->state == TARGET_DONE)
		return;

	/* The rule, and the others that a pattern rule makes with it. */
	if (step->rule != NULL) {
		use_pattern_rule(target, step->rule, step->names, step->stem, step->directory);
		group_pattern_targets(target, step->rule, step->names, step->stem, step->directory);
	} else {
		use_rule(target, step->suffix_rule, step->names[0], step->stem);
	}

	/* What the chain only passes through is intermediate. */
	chain_mark(target, step);
}

/*
 * Marks the target of a step as intermediate when nothing but the chain
 * names it, and as kept when a special target says that its file stays.
 */
static void
chain_mark(
	struct target *target,
	const struct chain_step *step)
{
	const struct target *pattern;

	/* The pattern of its rule, which .PRECIOUS and .NOTINTERMEDIATE may name. */
	pattern = NULL;
	if (step->rule != NULL)
		pattern = target_lookup(step->rule->target_pattern);

	/* One that a makefile names is a file like any other, unless it is named for this. */
	if (not_intermediate_all || target->not_intermediate)
		return;
	if (pattern != NULL && pattern->not_intermediate)
		return;
	if (step->mentioned &&
	    !target->named_intermediate &&
	    !target->named_secondary)
		return;

	/* It is made when it is needed. */
	target->intermediate = 1;

	/* Its file stays when it is secondary or precious. */
	if (secondary_all || target->named_secondary || target->precious)
		target->kept = 1;
	if (pattern != NULL && pattern->precious)
		target->kept = 1;
}

/* Takes the steps that were added after a given one (NULL: all) out of a search. */
static void
chain_drop(
	struct chain_search *search,
	const struct chain_step *until)
{
	struct chain_step *step;

	/* Each, newest first. */
	while (search->steps != until) {
		step = search->steps;
		search->steps = step->next;
		chain_free(step);
	}
}

/* Frees a step with its strings. */
static void
chain_free(
	struct chain_step *step)
{
	size_t index;

	/* The prerequisites, then the rest. */
	for (index = 0; index < step->name_count; index++)
		free(step->names[index]);
	free(step->names);
	free(step->name);
	free(step->stem);
	free(step->directory);
	free(step);
}

/*
 * Tries each pattern rule with a recipe whose target pattern matches the
 * target and whose prerequisites exist or ought to; returns 1 when one is
 * used.
 */
static int
try_pattern_rules(
	struct target *target)
{
	struct pattern_rule *rule;
	char **names;
	char *stem;
	char *directory;
	size_t index;
	size_t total;
	int matched;
	int present;
	int exists;
	int usable;

	/* Each rule in the order it was read. */
	for (rule = pattern_rules; rule != NULL; rule = rule->next) {
		present = target_has_recipe(rule->holder);
		if (!present)
			continue;
		matched = pattern_stem(rule->target_pattern, rule->target_percent, target->name, &stem, &directory);
		if (!matched)
			continue;

		/* Every prerequisite, order-only ones too, named from the stem, must exist or ought to. */
		total = rule->prerequisite_count + rule->order_only_count;
		names = make_malloc((total + 1U) * sizeof(*names));
		usable = 1;
		for (index = 0; index < total; index++) {
			names[index] = apply_stem(rule->prerequisites[index], rule->percents[index], stem, directory);
			exists = ought_to_exist(names[index]);
			if (!exists)
				usable = 0;
		}

		/* The rule is used, for the target and for the others it makes with it. */
		if (usable) {
			use_pattern_rule(target, rule, names, stem, directory);
			group_pattern_targets(target, rule, names, stem, directory);
		}

		/* The names and the stem are done with. */
		for (index = 0; index < total; index++)
			free(names[index]);
		free(names);
		free(stem);
		free(directory);
		if (usable)
			return 1;
	}

	/* None applies. */
	return 0;
}

/*
 * Gives a target a pattern rule's recipe, the stem, and the rule's
 * prerequisites, named from the stem already, before the target's own.
 */
static void
use_pattern_rule(
	struct target *target,
	const struct pattern_rule *rule,
	char **names,
	const char *stem,
	const char *directory)
{
	struct target *prerequisite;
	size_t index;
	int order_only;

	/* The recipe, and the stem after the directory that was set apart. */
	target->recipe = rule->holder->recipe;
	target->stem = make_malloc(strlen(directory) + strlen(stem) + 1U);
	strcpy(target->stem, directory);
	strcat(target->stem, stem);

	/* The prerequisites, the last put in front first. */
	for (index = rule->prerequisite_count + rule->order_only_count; index > 0; index--) {
		prerequisite = target_enter(names[index - 1U]);

		/* The order-only ones are after the ordinary ones. */
		order_only = 0;
		if (index > rule->prerequisite_count)
			order_only = 1;

		/* In front of those put there already. */
		prepend_dependency(target, prerequisite, order_only, rule->waits[index - 1U]);
	}

	/* The first of them is $<. */
	if (rule->prerequisite_count > 0)
		target->implicit_first = target_lookup(names[0]);
}

/*
 * Makes the targets that the other target patterns of a rule name from
 * the same stem one group with the target the rule was chosen for.  They
 * take the rule too, so that whichever is looked at first runs the recipe
 * for all.  One that has a recipe or a group of its own, that is phony,
 * or that was looked at already is left as it is.
 */
static void
group_pattern_targets(
	struct target *target,
	const struct pattern_rule *rule,
	char **names,
	const char *stem,
	const char *directory)
{
	const struct pattern_rule *other;
	struct target **members;
	struct target *member;
	const char *slash;
	char *name;
	size_t count;
	int present;

	/* A target that a grouped rule named stays in that group. */
	if (target->group != NULL)
		return;

	/* Room for the target and one for each pattern of the rule. */
	count = 1;
	for (other = rule->first;
	     other != NULL && other->first == rule->first;
	     other = other->next)
		count++;

	/* The target comes first. */
	members = make_malloc(count * sizeof(*members));
	members[0] = target;

	/* The target each other pattern names. */
	count = 1;
	for (other = rule->first;
	     other != NULL && other->first == rule->first;
	     other = other->next) {
		/* As when a target is matched, a pattern with a slash takes the directory into its %. */
		slash = strchr(other->target_pattern, '/');
		if (slash != NULL) {
			name = apply_stem(other->target_pattern, other->target_percent, target->stem, "");
		} else {
			name = apply_stem(other->target_pattern, other->target_percent, stem, directory);
		}

		/* The target itself is in already. */
		member = target_enter(name);
		free(name);
		if (member == target)
			continue;

		/* Any other can be made by a rule now. */
		member->is_target = 1;

		/* One that is made another way does not join. */
		present = target_has_recipe(member);
		if (present ||
		    member->phony ||
		    member->is_double_colon ||
		    member->group != NULL)
			continue;

		/* Nor does one that was looked at already. */
		if (member->state != TARGET_UNVISITED)
			continue;

		/* It takes the rule and joins. */
		use_pattern_rule(member, other, names, stem, directory);
		members[count] = member;
		count++;
	}

	/* The group, unless the target is alone. */
	rule_group(members, count);
	if (target->group != NULL)
		target->group->by_pattern = 1;

	/* The group has its own list of them. */
	free(members);
}

/*
 * Matches a name against a pattern, given with its %.  A pattern without a
 * slash matches the file part of the name, and the directory part is
 * returned apart.  Returns 1 with the stem and the directory (both
 * allocated), or 0.
 */
static int
pattern_stem(
	const char *pattern,
	const char *percent,
	const char *name,
	char **stem,
	char **directory)
{
	const char *base;
	const char *slash;
	size_t prefix_length;
	size_t suffix_length;
	size_t length;
	int compare;

	/* Without a slash in the pattern, the directory is set apart. */
	base = name;
	slash = strchr(pattern, '/');
	if (slash == NULL) {
		slash = strrchr(name, '/');
		if (slash != NULL)
			base = slash + 1;
	}

	/* The text before and after the %. */
	prefix_length = (size_t)(percent - pattern);
	suffix_length = strlen(percent + 1);
	length = strlen(base);
	if (length < prefix_length + suffix_length)
		return 0;
	compare = strncmp(base, pattern, prefix_length);
	if (compare != 0)
		return 0;
	compare = strcmp(base + length - suffix_length, percent + 1);
	if (compare != 0)
		return 0;

	/* Succeeded: what the % matched, and the directory set apart. */
	*stem = make_strndup(base + prefix_length, length - prefix_length - suffix_length);
	*directory = make_strndup(name, (size_t)(base - name));
	return 1;
}

/*
 * Matches a whole name against the target pattern of a static pattern
 * rule.  Returns 1 with what the % matched (allocated), or 0.
 */
static int
static_stem(
	const char *pattern,
	const char *percent,
	const char *name,
	char **stem)
{
	size_t prefix_length;
	size_t suffix_length;
	size_t length;
	int compare;

	/* The text before and after the % must start and end the name. */
	prefix_length = (size_t)(percent - pattern);
	suffix_length = strlen(percent + 1);
	length = strlen(name);
	if (length < prefix_length + suffix_length)
		return 0;
	compare = strncmp(name, pattern, prefix_length);
	if (compare != 0)
		return 0;
	compare = strcmp(name + length - suffix_length, percent + 1);
	if (compare != 0)
		return 0;

	/* Succeeded: what the % matched. */
	*stem = make_strndup(name + prefix_length, length - prefix_length - suffix_length);
	return 1;
}

/* Returns a pattern with its %, if it has one, replaced by the stem, after the directory. */
static char *
apply_stem(
	const char *pattern,
	const char *percent,
	const char *stem,
	const char *directory)
{
	struct buffer name;

	/* The directory, then the pattern with the stem in place of %. */
	memset(&name, 0, sizeof(name));
	buffer_add_string(&name, directory);
	if (percent == NULL) {
		buffer_add_string(&name, pattern);
	} else {
		buffer_add(&name, pattern, (size_t)(percent - pattern));
		buffer_add_string(&name, stem);
		buffer_add_string(&name, percent + 1);
	}

	/* Succeeded. */
	return buffer_finish(&name);
}

/*
 * Tries the suffix rules as POSIX orders them: for a target that ends
 * with a known suffix, each other known suffix in order (a double-suffix
 * rule .s.t); then, for any target, each known suffix for a
 * single-suffix rule (.s).  A rule applies when the prerequisite exists
 * or ought to.  Returns 1 when one is used.
 */
static int
try_suffix_rules(
	struct target *target)
{
	struct target *rule;
	struct buffer prerequisite;
	char *stem;
	size_t target_suffix;
	size_t source;
	size_t length;
	int ends;
	int exists;
	int used;

	/* Double-suffix rules, for each known suffix the target ends with. */
	for (target_suffix = 0; target_suffix < suffix_count; target_suffix++) {
		ends = ends_with(target->name, suffixes[target_suffix]);
		if (!ends)
			continue;
		length = strlen(target->name) - strlen(suffixes[target_suffix]);
		stem = make_strndup(target->name, length);

		/* Each source suffix in order. */
		for (source = 0; source < suffix_count; source++) {
			rule = suffix_rule(suffixes[source], suffixes[target_suffix]);
			if (rule == NULL)
				continue;
			memset(&prerequisite, 0, sizeof(prerequisite));
			buffer_add_string(&prerequisite, stem);
			buffer_add_string(&prerequisite, suffixes[source]);
			exists = ought_to_exist(prerequisite.text);
			used = 0;
			if (exists)
				used = use_rule(target, rule, prerequisite.text, stem);
			free(prerequisite.text);
			if (used) {
				free(stem);
				return 1;
			}
		}

		/* The stem is done with. */
		free(stem);
	}

	/* Single-suffix rules: the target's name with each suffix added. */
	for (source = 0; source < suffix_count; source++) {
		rule = suffix_rule(suffixes[source], "");
		if (rule == NULL)
			continue;
		memset(&prerequisite, 0, sizeof(prerequisite));
		buffer_add_string(&prerequisite, target->name);
		buffer_add_string(&prerequisite, suffixes[source]);
		exists = ought_to_exist(prerequisite.text);
		used = 0;
		if (exists)
			used = use_rule(target, rule, prerequisite.text, target->name);
		free(prerequisite.text);
		if (used)
			return 1;
	}

	/* None applies. */
	return 0;
}

/* Gives a target a suffix rule's recipe, the stem and the prerequisite first; returns 1. */
static int
use_rule(
	struct target *target,
	struct target *rule,
	const char *prerequisite,
	const char *stem)
{
	struct target *source;

	/* The recipe and the stem. */
	target->recipe = rule->recipe;
	target->stem = make_strdup(stem);

	/* The prerequisite, first among the target's. */
	source = target_enter(prerequisite);
	prepend_dependency(target, source, 0, 0);
	target->implicit_first = source;

	/* Succeeded. */
	return 1;
}

/* Puts a prerequisite, order-only or not, waiting for those before it or not, at the head of a target's list. */
static void
prepend_dependency(
	struct target *target,
	struct target *prerequisite,
	int order_only,
	int wait)
{
	struct dependency *dependency;

	/* A new entry before the others; an empty list gets its tail too. */
	dependency = make_malloc(sizeof(*dependency));
	dependency->target = prerequisite;
	dependency->order_only = order_only;
	dependency->wait = wait;
	dependency->dropped = 0;
	dependency->next = target->dependencies;
	if (target->dependencies == NULL)
		target->dependencies_tail = &dependency->next;
	target->dependencies = dependency;
}

/*
 * Reports whether a file exists or ought to exist: it is there, or some
 * rule names it as a target.
 */
static int
ought_to_exist(
	const char *name)
{
	struct target *target;
	struct stat status;
	char *found;
	int error;

	/* A target of some rule. */
	target = target_lookup(name);
	if (target != NULL && target->is_target)
		return 1;

	/* A file that is there. */
	error = stat(name, &status);
	if (error == 0)
		return 1;

	/* A file a vpath directory holds. */
	found = rule_vpath_search(name);
	if (found != NULL) {
		free(found);
		return 1;
	}

	/* Neither. */
	return 0;
}

/* Returns directory/name when that file exists, allocated, or NULL. */
static char *
search_directory(
	const char *directory,
	size_t length,
	const char *name)
{
	struct stat status;
	struct buffer path;
	int error;

	/* The joined path. */
	memset(&path, 0, sizeof(path));
	buffer_add(&path, directory, length);
	buffer_add_char(&path, '/');
	buffer_add_string(&path, name);

	/* It must be there. */
	error = stat(path.text, &status);
	if (error != 0) {
		free(path.text);
		return NULL;
	}

	/* Succeeded. */
	return buffer_finish(&path);
}

/* Reports whether a name matches the pattern of a vpath directive (one % for any text; without %, the name itself). */
static int
vpath_matches(
	const struct vpath_entry *entry,
	const char *name)
{
	const char *pattern;
	const char *percent;
	size_t prefix_length;
	size_t suffix_length;
	size_t length;
	int compare;

	/* Without % the pattern is the name. */
	pattern = entry->text;
	percent = entry->percent;
	if (percent == NULL) {
		compare = strcmp(pattern, name);
		if (compare == 0)
			return 1;
		return 0;
	}

	/* The text before and after the % at the two ends of the name. */
	prefix_length = (size_t)(percent - pattern);
	suffix_length = strlen(percent + 1);
	length = strlen(name);
	if (length < prefix_length + suffix_length)
		return 0;
	compare = strncmp(name, pattern, prefix_length);
	if (compare != 0)
		return 0;
	compare = strcmp(name + length - suffix_length, percent + 1);
	if (compare != 0)
		return 0;

	/* Succeeded. */
	return 1;
}

/* Reports whether a name ends with a suffix and is longer than it. */
static int
ends_with(
	const char *name,
	const char *suffix)
{
	size_t length;
	size_t suffix_length;
	int compare;

	/* The name must hold more than the suffix. */
	length = strlen(name);
	suffix_length = strlen(suffix);
	if (length <= suffix_length)
		return 0;

	/* Succeeded when the end matches. */
	compare = strcmp(name + length - suffix_length, suffix);
	if (compare == 0)
		return 1;
	return 0;
}

/* Returns the suffix rule of two suffixes (the second empty for a single-suffix rule) when it has a recipe, or NULL. */
static struct target *
suffix_rule(
	const char *first,
	const char *second)
{
	struct target *rule;
	char *name;
	int present;

	/* The rule's name is the two suffixes together. */
	name = make_malloc(strlen(first) + strlen(second) + 1U);
	strcpy(name, first);
	strcat(name, second);
	rule = target_lookup(name);
	free(name);
	if (rule == NULL)
		return NULL;

	/* A suffix rule with prerequisites is an ordinary target (POSIX). */
	present = target_has_recipe(rule);
	if (!present || rule->dependencies != NULL)
		return NULL;

	/* Succeeded. */
	return rule;
}
