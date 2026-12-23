/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bringing of targets up to date.
 *
 * A target is made after its prerequisites, left to right and depth
 * first, and at most once in a run.  It is remade when it is phony, when
 * its file does not exist, or when a prerequisite is newer (or was just
 * remade and has no file).  A target without a recipe gets one from an
 * implicit rule or from .DEFAULT; one without either and without a file
 * is an error unless some rule names it as a target.  -q, -t and -k
 * change what happens then.
 *
 * An intermediate target, which only a chain of implicit rules needs, is
 * no reason to run anything when its file is missing: it counts as being
 * as old as its newest prerequisite.  It is made when a target that needs
 * it turns out to be out of date, and what was made that way is removed
 * at the end.
 *
 * With -j several recipes run at once.  The graphs of the goals are
 * walked together, in the order of the goals, and again each time a
 * recipe ends: a walk starts the recipe of every target whose
 * prerequisites are done while a job is free, and a target whose
 * prerequisites or recipe are still running is pending until a later
 * walk finds them done.  A walk stops at the first target that needs a
 * job when none is free, so that with one job the targets are looked at
 * in the same order, and at the same moments, as a serial make does.
 * With more jobs the recipes of several goals run at once, so what must
 * be made in an order that no rule states needs separate runs of make.
 */

#include "make.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Set when -q finds a target that is not up to date: make ends with status 1. */
int make_question_failed;

/*
 * The time of a target that was made but has no file (a phony target, or
 * a rule that makes nothing): newer than any file.
 */
#define UPDATE_TIME_NEW 0x7fffffffffffffffLL

/*
 * The intermediate targets whose missing files this run set out to make,
 * in that order, for update_remove_intermediates().
 */
static struct target **made_intermediates;
static size_t made_intermediate_count;

/*
 * The empty table of the targets that have no variables of their own, once
 * a variable is private; made when the first of them is visited, and kept
 * until make ends.  Nothing is ever put into it.
 */
static struct variable_set *no_variables;

/*
 * Set when a recipe that ran as a job fails without -k: no other recipe is
 * to be started.  It is never cleared, since make ends after such a
 * failure.
 */
static int recipe_stops_make;

/*
 * A set of names, for the lists of prerequisites that hold each name once.
 * It has twice as many slots as names may come, so that each is found in a
 * few steps however many they are.  It only points to the names, and lives
 * while the lists of one recipe are built.
 */
struct name_set {
	const char **slots;		/* a name, or NULL for a free slot */
	size_t count;			/* how many slots there are, a power of two */
};

static int walk_goals(struct goal *goals, size_t count, int report);
static int goals_left(const struct goal *goals, size_t count, size_t first);
static void report_goal(const struct goal *goal);
static int update_target(struct target *target, const struct variable_scope *scope, const char *parent);
static void first_visit(struct target *target, const struct variable_scope *scope);
static int update_double_colon(struct target *target);
static int update_rule(struct target *target, const struct variable_scope *scope, const char *parent, int always);
static int update_prerequisites(struct target *target, const struct variable_scope *scope, int needed);
static int update_intermediate(struct target *target, const struct variable_scope *scope);
static int update_group_prerequisites(struct target *target, int needed);
static int needs_intermediate(const struct target *target);
static int lacks_prerequisite(const struct target *target);
static int out_of_date(const struct target *target);
static int group_out_of_date(const struct target *target);
static int has_newer_prerequisite(const struct target *owner, const struct target *target);
static int is_newer(const struct target *prerequisite, const struct target *target);
static int no_rule(struct target *target, const char *parent);
static int remake(struct target *target, const struct variable_scope *scope);
static void remade_time(struct target *target);
static void group_follow(struct target *target, enum target_state state, int failed);
static void note_intermediate(struct target *target);
static void warn_not_made(const struct target *target, const struct target *member);
static void build_automatic(struct target *target, struct automatic *automatic, struct buffer *newer, struct buffer *unique, struct buffer *all, struct buffer *order_only);
static void name_set_start(struct name_set *set, size_t names);
static int name_set_add(struct name_set *set, const char *name);
static void explicit_stem(struct target *target);
static int touch_target(struct target *target);
static const char *file_of(const struct target *target);

/*
 * Brings goals up to date; returns 0, or 1 when any could not be made.
 * The goals are made at the same time as far as jobs are free, and one
 * after another when only one recipe may run.  With -k the others are
 * still made after one fails; without it the recipes that are running are
 * waited for and no other is started.  With report set, says of each goal
 * for which nothing was run that there was nothing to do.
 */
int
update_goals(
	struct goal *goals,
	size_t count,
	int report)
{
	size_t running;
	int failed;
	int any_failed;
	int left;

	/* Walks the goals, again each time a recipe ends, until each is done or a failure stops make. */
	any_failed = 0;
	for (;;) {
		/* As far as each of them can go now. */
		failed = walk_goals(goals, count, report);
		if (failed)
			any_failed = 1;

		/* Without -k nothing is walked after a failure. */
		if (any_failed && !make_options.keep_going)
			break;

		/* Every goal is done. */
		left = goals_left(goals, count, 0);
		if (!left)
			break;

		/* A recipe that ends may free a job, or what a goal waits for. */
		job_wait();

		/* One that failed without -k stops make before a walk could start more. */
		if (recipe_stops_make) {
			any_failed = 1;
			break;
		}
	}

	/* Without -k a failure lets the recipes that are running finish, as GNU make does, and says so. */
	running = job_running();
	if (any_failed && !make_options.keep_going && running > 0) {
		fflush(stdout);
		fprintf(stderr,
			"%s: *** Waiting for unfinished jobs....\n",
			make_program());
	}

	/* Waits until none is running. */
	while (running > 0) {
		job_wait();
		running = job_running();
	}

	/* A token taken for a recipe that did not come goes back for other makes. */
	job_server_finish();

	/* Succeeded: 0, or 1 when any goal could not be made. */
	return any_failed;
}

/*
 * Takes the end of a recipe that ran as a job: the target's time is read
 * again, and the target is done.
 */
void
update_recipe_done(
	struct target *target,
	int failed)
{
	/* The time of what the recipe made. */
	remade_time(target);

	/* The target is done, made or not, and so are those it was made with. */
	target->failed = failed;
	target->state = TARGET_DONE;
	group_follow(target, TARGET_DONE, failed);

	/* Without -k a recipe that failed stops make: nothing more is started. */
	if (failed && !make_options.keep_going)
		recipe_stops_make = 1;
}

/*
 * Removes the files of the intermediate targets that this run made, at its
 * end, and shows the command it stands for as GNU make does.  Those that
 * were there before, that a goal or .SECONDARY or .PRECIOUS keeps, or that
 * are directories stay.
 */
void
update_remove_intermediates(
	void)
{
	struct target *target;
	struct stat status;
	const char *start;
	size_t index;
	int error;

	/* Each one, after the rm that starts the line. */
	start = "rm";
	for (index = 0; index < made_intermediate_count; index++) {
		target = made_intermediates[index];
		if (target->kept)
			continue;

		/* Its file; with -n there is none, and it is only shown. */
		if (!make_options.dry_run) {
			error = lstat(target->name, &status);
			if (error != 0 || S_ISDIR(status.st_mode))
				continue;
			error = unlink(target->name);
			if (error != 0) {
				make_message("unlink: %s: %s", target->name, strerror(errno));
				continue;
			}
		}

		/* The command, unless silent. */
		if (!make_options.silent) {
			printf("%s %s", start, target->name);
			start = "";
		}
	}

	/* The end of the line, when there was one. */
	if (start[0] == '\0')
		printf("\n");
	fflush(stdout);
	made_intermediate_count = 0;
}

/*
 * Reads the modification time of a target's file into the target.
 */
void
update_time_of(
	struct target *target)
{
	struct stat status;
	int error;

	/* The file where its name says, or where VPATH found it. */
	error = stat(target->name, &status);
	if (error != 0 && !target->phony && target->path == NULL)
		target->path = rule_vpath_search(target->name);
	if (error != 0 && target->path != NULL)
		error = stat(target->path, &status);

	/* A file that is not there. */
	if (error != 0) {
		target->exists = 0;
		target->seconds = 0;
		target->nanoseconds = 0;
		return;
	}

	/* Succeeded: its time, to the nanosecond. */
	target->exists = 1;
	target->seconds = (long long)status.st_mtim.tv_sec;
	target->nanoseconds = (long)status.st_mtim.tv_nsec;
}

/*
 * Walks each goal that is not done, in order, in the global scope and as
 * far as it can go now.  The walk ends at a goal that waits while no job
 * is free.  Returns 1 when a goal failed in this walk, else 0.
 */
static int
walk_goals(
	struct goal *goals,
	size_t count,
	int report)
{
	struct goal *goal;
	size_t before;
	size_t index;
	int result;
	int any_failed;
	int slot;
	int left;

	/* Each goal in turn. */
	any_failed = 0;
	for (index = 0; index < count; index++) {
		goal = &goals[index];
		if (goal->done)
			continue;

		/* As far as it can go, counting the commands started for it alone. */
		before = make_commands_started;
		result = update_target(goal->target, &make_global_scope, NULL);
		goal->started += make_commands_started - before;

		/* One that waits. */
		if (result == UPDATE_PENDING) {
			/* With a free job the next goal is walked too. */
			slot = job_slot_free();
			if (slot)
				continue;

			/* Without one the walk looks no further, as a serial make would not. */
			left = goals_left(goals, count, index + 1U);
			if (left)
				job_want_slot();

			/* The walk ends here. */
			break;
		}

		/* It is done, made or not. */
		goal->done = 1;
		if (!result) {
			if (report)
				report_goal(goal);

			/* Made: the next one. */
			continue;
		}

		/* One that failed stops the walk, unless -k. */
		any_failed = 1;
		if (!make_options.keep_going)
			break;

		/* With -k it is said, and the others are still made. */
		make_message("Target '%s' not remade because of errors.", goal->target->name);
	}

	/* Reports whether a goal failed. */
	return any_failed;
}

/* Reports whether a goal from the first one on is not done. */
static int
goals_left(
	const struct goal *goals,
	size_t count,
	size_t first)
{
	size_t index;

	/* Each one from there. */
	for (index = first; index < count; index++) {
		if (!goals[index].done)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Says why nothing was run for a goal that is up to date, as GNU make
 * does, unless silent or asked a question.
 */
static void
report_goal(
	const struct goal *goal)
{
	const struct target *target;
	int present;

	/* Something was run for it, or nothing is to be said. */
	if (goal->started > 0 || make_options.silent || make_options.question)
		return;

	/* A phony target, or one without a recipe, has no file to be up to date. */
	target = goal->target;
	present = target_has_recipe(target);
	if (target->phony || !present) {
		printf("%s: Nothing to be done for '%s'.\n", make_program(), target->name);
	} else {
		printf("%s: '%s' is up to date.\n", make_program(), target->name);
	}

	/* Goes out now, before what the recipes of other goals that are running write. */
	fflush(stdout);
}

/*
 * Brings one target up to date; returns 0, 1 when it could not be made,
 * or UPDATE_PENDING while its prerequisites or its recipe are running.
 * parent names the target that needs it, for messages.
 */
static int
update_target(
	struct target *target,
	const struct variable_scope *scope,
	const char *parent)
{
	int result;

	/* Once a run. */
	if (target->state == TARGET_DONE)
		return target->failed;

	/* Its recipe is running. */
	if (target->state == TARGET_RUNNING)
		return UPDATE_PENDING;

	/* The first time, the target takes its scope, its time and any implicit rule. */
	if (target->state == TARGET_UNVISITED)
		first_visit(target, scope);

	/*
	 * in_walk marks the target as on the walk's path while its
	 * prerequisites are walked: a prerequisite that meets it closes a
	 * loop.
	 */
	target->in_walk = 1;
	if (target->is_double_colon) {
		result = update_double_colon(target);
	} else {
		result = update_rule(target, target->scope, parent, 0);
	}

	/* The target leaves the walk's path. */
	target->in_walk = 0;

	/* Still waiting, or its recipe started. */
	if (result == UPDATE_PENDING)
		return UPDATE_PENDING;

	/* The target is done, made or not. */
	target->failed = result;
	target->state = TARGET_DONE;

	/* Succeeded: 0, or 1 when the target could not be made. */
	return result;
}

/*
 * Looks at a target for the first time: the variables its prerequisites
 * and recipe see (its own in front of those of the target that needed
 * it), its file's time, and an implicit rule when it has no recipe.
 */
static void
first_visit(
	struct target *target,
	const struct variable_scope *scope)
{
	struct variable_set *own;
	int has_private;
	int present;

	/* The target is pending from now on. */
	target->state = TARGET_PENDING;

	/* The target's own variables reach its prerequisites and its recipe. */
	target->scope = scope;
	own = target->variables;

	/*
	 * A private variable of what needed it is not to be seen here: without
	 * variables of its own the target needs an empty table first, unless the
	 * scope starts with one already.
	 */
	has_private = variable_has_private();
	if (own == NULL && has_private) {
		if (no_variables == NULL)
			no_variables = variable_new_set();
		if (scope->set != no_variables)
			own = no_variables;
	}

	/* The table in front of those of what needed it. */
	if (own != NULL) {
		target->own_scope.set = own;
		target->own_scope.parent = scope;
		target->own_scope.of_function = 0;
		target->scope = &target->own_scope;
	}

	/* A double-colon target looks at each rule when it comes to it. */
	if (target->is_double_colon)
		return;

	/* A target without a recipe may get one from an implicit rule. */
	update_time_of(target);
	present = target_has_recipe(target);
	if (!present && !target->phony)
		rule_find_implicit(target);
}

/*
 * Brings a double-colon target up to date: each of its rules, in the
 * order they were read, runs its recipe when its own prerequisites say
 * so (a rule without prerequisites always runs).  A rule starts only
 * after the one before it is done.  Returns 0, 1 or UPDATE_PENDING.
 */
static int
update_double_colon(
	struct target *target)
{
	struct target *rules[256];
	struct target *rule;
	size_t count;
	size_t index;
	int failed;
	int always;

	/* The rules were gathered newest first; they run oldest first. */
	count = 0;
	for (rule = target->double_colon;
	     rule != NULL && count < sizeof(rules) / sizeof(rules[0]);
	     rule = rule->double_colon) {
		rules[count] = rule;
		count++;
	}

	/* Brings each rule up to date, against the target's file as it stands. */
	failed = 0;
	for (index = count; index > 0; index--) {
		rule = rules[index - 1U];

		/* A rule whose recipe runs holds the later ones. */
		if (rule->state == TARGET_RUNNING)
			return UPDATE_PENDING;

		/* A rule that is done counts as it ended; any other is walked. */
		if (rule->state != TARGET_DONE) {
			/* The first time, the rule takes the target's scope and its time. */
			if (rule->state == TARGET_UNVISITED) {
				rule->state = TARGET_PENDING;
				rule->scope = target->scope;
				update_time_of(rule);
			}

			/* The rule's prerequisites, then its recipe. */
			always = 0;
			if (rule->dependencies == NULL)
				always = 1;
			failed = update_rule(rule, target->scope, NULL, always);
			if (failed == UPDATE_PENDING)
				return UPDATE_PENDING;
			rule->failed = failed;
			rule->state = TARGET_DONE;
		}

		/* The rule is done. */
		failed = rule->failed;
		if (failed && !make_options.keep_going)
			break;
		if (rule->remade)
			target->remade = 1;
	}

	/* The target's time is its file's now. */
	update_time_of(target);
	if (target->remade && !target->exists) {
		target->seconds = UPDATE_TIME_NEW;
		target->nanoseconds = 0;
	}

	/* Reports a rule that failed. */
	if (failed)
		return 1;

	/* Succeeded. */
	return 0;
}

/*
 * Makes a target's prerequisites, then its recipe when the target is out
 * of date (always set: in any case).  Returns 0, 1 or UPDATE_PENDING.
 */
static int
update_rule(
	struct target *target,
	const struct variable_scope *scope,
	const char *parent,
	int always)
{
	int failed;
	int needed;
	int must;
	int present;

	/*
	 * Goes through what the target needs, a second time only when it is out
	 * of date and an intermediate prerequisite was only looked at: that one
	 * is needed then.
	 */
	needed = 0;
	for (;;) {
		/* The prerequisites first. */
		failed = update_prerequisites(target, scope, needed);
		if (failed == UPDATE_PENDING)
			return UPDATE_PENDING;
		if (failed)
			return 1;

		/* The others of its group need theirs too before the one recipe runs. */
		if (target->group != NULL) {
			failed = update_group_prerequisites(target, needed);
			if (failed == UPDATE_PENDING)
				return UPDATE_PENDING;
			if (failed)
				return 1;
		}

		/* The target is out of date when it, or another of its group, is; with -B, when it has a recipe. */
		must = always;
		if (!must && make_options.always_make)
			must = target_has_recipe(target);
		if (!must)
			must = out_of_date(target);
		if (!must && target->group != NULL)
			must = group_out_of_date(target);

		/* A target that is up to date needs nothing more. */
		if (!must)
			return 0;

		/* The recipe may run when everything it needs was made. */
		if (needed)
			break;
		needed = needs_intermediate(target);
		if (!needed)
			break;
	}

	/* Without a recipe: .DEFAULT's, or nothing to do for a target some rule names or a file that is there. */
	present = target_has_recipe(target);
	if (!present && !target->phony && !target->exists) {
		if (!target->is_target && target->dependencies == NULL) {
			target->recipe = rule_default_recipe();
			present = target_has_recipe(target);
			if (!present) {
				failed = no_rule(target, parent);
				return failed;
			}
		}
	}

	/* Runs the recipe, or does what -q and -t make of it. */
	failed = remake(target, scope);

	/* Succeeded: 0, 1 or UPDATE_PENDING as the remaking went. */
	return failed;
}

/*
 * Makes each prerequisite of a target in order; with -k the others are
 * still made after one fails.  One that waits for .WAIT, or for a
 * .NOTPARALLEL target's earlier prerequisites, and one that finds no free
 * job end the walk of the list for now.  An intermediate one whose file is
 * missing is only looked at unless needed is set.  Returns 0, 1 when any
 * failed, or UPDATE_PENDING while any is not done.
 */
static int
update_prerequisites(
	struct target *target,
	const struct variable_scope *scope,
	int needed)
{
	struct dependency *dependency;
	int result;
	int any_failed;
	int any_pending;
	int slot;

	/* Walks each one, left to right. */
	any_failed = 0;
	any_pending = 0;
	for (dependency = target->dependencies;
	     dependency != NULL;
	     dependency = dependency->next) {
		/* A prerequisite that closed a loop is not followed again. */
		if (dependency->dropped)
			continue;

		/* .WAIT and .NOTPARALLEL hold it until those before it are done. */
		if (any_pending && (dependency->wait || target->not_parallel))
			break;

		/* One that is on the walk's path needs itself: the loop is dropped. */
		if (dependency->target->in_walk) {
			make_message("Circular %s <- %s dependency dropped.",
				     target->name,
				     dependency->target->name);
			dependency->dropped = 1;
			continue;
		}

		/* The prerequisite, as far as it can go now. */
		if (dependency->target->intermediate && !needed) {
			result = update_intermediate(dependency->target, scope);
		} else {
			result = update_target(dependency->target, scope, target->name);
		}

		/* One that is not done yet. */
		if (result == UPDATE_PENDING) {
			any_pending = 1;

			/* Without a free job the walk looks no further, as a serial make would not. */
			slot = job_slot_free();
			if (!slot) {
				if (dependency->next != NULL)
					job_want_slot();
				break;
			}

			/* Otherwise the walk goes on to the next prerequisite. */
			continue;
		}

		/* One that failed stops the list, unless -k. */
		if (!result)
			continue;
		any_failed = 1;
		if (!make_options.keep_going)
			break;
	}

	/* Reports a prerequisite that failed, then one that is not done. */
	if (any_failed && !make_options.keep_going)
		return 1;
	if (any_pending)
		return UPDATE_PENDING;
	if (any_failed)
		return 1;

	/* Succeeded: every prerequisite is up to date. */
	return 0;
}

/*
 * Looks at an intermediate target for one that may not need it: brings
 * what it is made from up to date and, when its file is missing, gives it
 * the time of the newest of that instead of making it.  One whose file is
 * there is a target like any other.  Returns as update_target() does.
 */
static int
update_intermediate(
	struct target *target,
	const struct variable_scope *scope)
{
	struct dependency *dependency;
	const struct target *prerequisite;
	int result;

	/* One whose file is there, or that another target needed already. */
	if (target->state == TARGET_UNVISITED)
		first_visit(target, scope);
	if (target->exists ||
	    target->state == TARGET_DONE ||
	    target->state == TARGET_RUNNING) {
		result = update_target(target, scope, NULL);
		return result;
	}

	/* What it is made from, where another intermediate target is only looked at too. */
	target->in_walk = 1;
	result = update_prerequisites(target, target->scope, 0);
	target->in_walk = 0;
	if (result != 0)
		return result;

	/* The time of the newest of it. */
	target->passed_over = 1;
	target->seconds = 0;
	target->nanoseconds = 0;
	for (dependency = target->dependencies;
	     dependency != NULL;
	     dependency = dependency->next) {
		if (dependency->order_only)
			continue;

		/* One that is made without a file, or in any case, is newer than any file. */
		prerequisite = dependency->target;
		if (prerequisite->phony || (prerequisite->remade && !prerequisite->exists)) {
			target->seconds = UPDATE_TIME_NEW;
			target->nanoseconds = 0;
			break;
		}

		/* A newer file. */
		if (prerequisite->seconds > target->seconds ||
		    (prerequisite->seconds == target->seconds &&
		     prerequisite->nanoseconds > target->nanoseconds)) {
			target->seconds = prerequisite->seconds;
			target->nanoseconds = prerequisite->nanoseconds;
		}
	}

	/* Succeeded: it was looked at. */
	return 0;
}

/*
 * Makes the prerequisites of the other targets of a target's group, which
 * one run of the recipe makes with it.  A member is looked at first, as
 * the target was, in the variables of what needed the target.  needed is
 * as in update_prerequisites().  Returns 0, 1 when any failed, or
 * UPDATE_PENDING while any is not done.
 */
static int
update_group_prerequisites(
	struct target *target,
	int needed)
{
	const struct variable_scope *outer;
	struct target *member;
	size_t index;
	int result;
	int any_failed;

	/* The scope the target was looked at in, before its own variables. */
	outer = target->scope;
	if (outer == &target->own_scope)
		outer = target->own_scope.parent;

	/* Each other member that is not done, running or on the walk's path. */
	any_failed = 0;
	for (index = 0; index < target->group->count; index++) {
		member = target->group->members[index];
		if (member == target || member->in_walk)
			continue;
		if (member->state == TARGET_DONE || member->state == TARGET_RUNNING)
			continue;
		if (member->state == TARGET_UNVISITED)
			first_visit(member, outer);

		/* Its prerequisites, as far as they can go now. */
		member->in_walk = 1;
		result = update_prerequisites(member, member->scope, needed);
		member->in_walk = 0;
		if (result == UPDATE_PENDING)
			return UPDATE_PENDING;
		if (!result)
			continue;
		any_failed = 1;
		if (!make_options.keep_going)
			break;
	}

	/* Succeeded: 0, or 1 when any failed. */
	return any_failed;
}

/*
 * Reports whether an intermediate prerequisite of a target, or of another
 * of its group, was only looked at and has still to be made.
 */
static int
needs_intermediate(
	const struct target *target)
{
	size_t index;
	int lacks;

	/* The target's own. */
	lacks = lacks_prerequisite(target);
	if (lacks)
		return 1;
	if (target->group == NULL)
		return 0;

	/* Those of the others of its group. */
	for (index = 0; index < target->group->count; index++) {
		lacks = lacks_prerequisite(target->group->members[index]);
		if (lacks)
			return 1;
	}

	/* None. */
	return 0;
}

/* Reports whether an intermediate prerequisite of one target was only looked at. */
static int
lacks_prerequisite(
	const struct target *target)
{
	const struct dependency *dependency;

	/* Each one that was passed over and not made since. */
	for (dependency = target->dependencies;
	     dependency != NULL;
	     dependency = dependency->next) {
		if (dependency->target->passed_over &&
		    dependency->target->state == TARGET_PENDING)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Reports whether a target is out of date: phony, missing, or older than
 * a prerequisite that is not order-only.
 */
static int
out_of_date(
	const struct target *target)
{
	int newer;

	/* Phony or missing. */
	if (target->phony || !target->exists)
		return 1;

	/* A newer prerequisite. */
	newer = has_newer_prerequisite(target, target);
	if (newer)
		return 1;

	/* Up to date. */
	return 0;
}

/*
 * Reports whether another target of a target's group makes the recipe
 * run: one of a grouped rule when it is out of date itself, and one of a
 * pattern rule, as in GNU make, only when a prerequisite of it is newer
 * than the target.
 */
static int
group_out_of_date(
	const struct target *target)
{
	struct target *member;
	size_t index;
	int must;

	/* Any one of them makes the recipe run. */
	for (index = 0; index < target->group->count; index++) {
		member = target->group->members[index];
		if (member == target)
			continue;
		if (target->group->by_pattern) {
			must = has_newer_prerequisite(member, target);
		} else {
			must = out_of_date(member);
		}

		/* One is enough. */
		if (must)
			return 1;
	}

	/* All up to date. */
	return 0;
}

/* Reports whether an owner's prerequisite that is not order-only is newer than a target. */
static int
has_newer_prerequisite(
	const struct target *owner,
	const struct target *target)
{
	struct dependency *dependency;
	int newer;

	/* Each one. */
	for (dependency = owner->dependencies;
	     dependency != NULL;
	     dependency = dependency->next) {
		if (dependency->order_only)
			continue;
		newer = is_newer(dependency->target, target);
		if (newer)
			return 1;
	}

	/* None is. */
	return 0;
}

/* Reports whether a prerequisite makes a target out of date. */
static int
is_newer(
	const struct target *prerequisite,
	const struct target *target)
{
	/* A target that is not there needs every prerequisite. */
	if (!target->exists)
		return 1;

	/* A prerequisite remade without a file (phony, or a rule that makes nothing) is new. */
	if (prerequisite->remade && !prerequisite->exists)
		return 1;
	if (prerequisite->phony)
		return 1;

	/* A prerequisite that is not there does not date the target, but what an intermediate one is made from does. */
	if (!prerequisite->exists && !prerequisite->passed_over)
		return 0;

	/* Compares the times, to the nanosecond. */
	if (prerequisite->seconds > target->seconds)
		return 1;
	if (prerequisite->seconds == target->seconds &&
	    prerequisite->nanoseconds > target->nanoseconds)
		return 1;

	/* Succeeded: the prerequisite is not newer. */
	return 0;
}

/*
 * Reports a target that nothing can make; ends make unless -k or recipes
 * are running, which it then lets finish.  Returns 1 (the target failed).
 */
static int
no_rule(
	struct target *target,
	const char *parent)
{
	size_t running;

	/* With -k the message has no Stop, and make goes on. */
	if (make_options.keep_going) {
		fflush(stdout);
		if (parent != NULL) {
			fprintf(stderr, "%s: *** No rule to make target '%s', needed by '%s'.\n", make_program(), target->name, parent);
		} else {
			fprintf(stderr, "%s: *** No rule to make target '%s'.\n", make_program(), target->name);
		}

		/* Reports the failure. */
		return 1;
	}

	/* While recipes run, make says it stops and fails the target, so that they are waited for. */
	running = job_running();
	if (running > 0) {
		fflush(stdout);
		if (parent != NULL) {
			fprintf(stderr, "%s: *** No rule to make target '%s', needed by '%s'.  Stop.\n", make_program(), target->name, parent);
		} else {
			fprintf(stderr, "%s: *** No rule to make target '%s'.  Stop.\n", make_program(), target->name);
		}

		/* Reports the failure. */
		return 1;
	}

	/* Otherwise make stops, after the tokens it holds go back to the jobserver. */
	job_server_finish();
	if (parent != NULL)
		make_fatal("No rule to make target '%s', needed by '%s'", target->name, parent);
	make_fatal("No rule to make target '%s'", target->name);
	return 1;
}

/*
 * Remakes a target that is out of date: with -q only notes it, with -t
 * touches its file, and otherwise runs its recipe as a job.  The target's
 * time is read again after.  Returns 0, 1, or UPDATE_PENDING while the
 * recipe runs or waits for a free job.
 */
static int
remake(
	struct target *target,
	const struct variable_scope *scope)
{
	struct recipe_variables *variables;
	struct target *member;
	size_t index;
	int present;
	int failed;
	int error;
	int ignore;
	int silent;
	int slot;

	/* -q: the answer is no. */
	target->remade = 1;
	present = target_has_recipe(target);
	if (make_options.question) {
		if (present && !target->phony)
			make_question_failed = 1;
		return 0;
	}

	/* A target with nothing to run is made as it is. */
	if (!present)
		return 0;

	/* -t: the file is touched, not made, with the others of its group that are not phony. */
	if (make_options.touch && !target->phony) {
		failed = touch_target(target);
		update_time_of(target);

		/* Those of a pattern rule are touched when they are needed themselves, as in GNU make. */
		if (target->group != NULL && target->group->by_pattern)
			return failed;

		/* Those of a grouped rule are touched with it. */
		if (target->group != NULL) {
			for (index = 0; index < target->group->count; index++) {
				member = target->group->members[index];
				if (member == target || member->phony)
					continue;
				error = touch_target(member);
				if (error)
					failed = 1;
			}
		}
		group_follow(target, TARGET_DONE, failed);
		return failed;
	}

	/* The recipe waits for a free job. */
	slot = job_slot_free();
	if (!slot) {
		job_want_slot();
		return UPDATE_PENDING;
	}

	/* An intermediate file that this recipe makes is removed at the end. */
	note_intermediate(target);
	if (target->group != NULL) {
		for (index = 0; index < target->group->count; index++) {
			member = target->group->members[index];
			if (member != target)
				note_intermediate(member);
		}
	}

	/* Fills the automatic variables, which the job owns from here. */
	variables = make_malloc(sizeof(*variables));
	memset(variables, 0, sizeof(*variables));
	explicit_stem(target);
	build_automatic(target,
			&variables->automatic,
			&variables->newer,
			&variables->unique,
			&variables->all,
			&variables->order_only);

	/* A target that VPATH found elsewhere is made again where its name says. */
	free(target->path);
	target->path = NULL;

	/* Failures are ignored for -i, .IGNORE, or the target's own .IGNORE. */
	ignore = 0;
	if (make_options.ignore_errors ||
	    make_ignore_all ||
	    target->ignore_errors)
		ignore = 1;

	/* Commands are not echoed for -s, .SILENT, or the target's own .SILENT. */
	silent = 0;
	if (make_options.silent ||
	    make_silent_all ||
	    target->silent)
		silent = 1;

	/* Starts the recipe, which may still be running when this returns. */
	failed = job_start(target, target->recipe, variables, scope, ignore, silent);
	if (failed == UPDATE_PENDING) {
		target->state = TARGET_RUNNING;
		group_follow(target, TARGET_RUNNING, 0);
		return UPDATE_PENDING;
	}

	/* The recipe ended at once: the time of what it made, and of the others of its group. */
	remade_time(target);
	group_follow(target, TARGET_DONE, failed);

	/* Reports a failed recipe. */
	if (failed)
		return 1;

	/* Succeeded: the recipe made the target. */
	return 0;
}

/*
 * Notes an intermediate target whose file is not there before its recipe
 * runs.  A symbolic link that leads nowhere is there, and so is, to be
 * safe, whatever make cannot look at.
 */
static void
note_intermediate(
	struct target *target)
{
	struct stat status;
	int error;

	/* A file that was there is not make's to remove. */
	if (!target->intermediate || target->exists)
		return;
	error = lstat(target->name, &status);
	if (error == 0 || errno != ENOENT)
		return;

	/* One more in the list. */
	made_intermediates = make_realloc(made_intermediates, (made_intermediate_count + 1U) * sizeof(struct target *));
	made_intermediates[made_intermediate_count] = target;
	made_intermediate_count++;
}

/*
 * Reads a target's time after its recipe: a target the recipe did not
 * make is new.
 */
static void
remade_time(
	struct target *target)
{
	/* The file as the recipe left it. */
	update_time_of(target);

	/* A target that is not there is newer than any file. */
	if (!target->exists) {
		target->seconds = UPDATE_TIME_NEW;
		target->nanoseconds = 0;
	}
}

/*
 * Gives the other targets of a target's group the state of the run of
 * the recipe that makes them all: running while it runs, and done, with
 * its result and the times of their files, when it ends.
 */
static void
group_follow(
	struct target *target,
	enum target_state state,
	int failed)
{
	struct target *member;
	size_t index;

	/* A target in no group makes only itself. */
	if (target->group == NULL)
		return;

	/* Each other member was remade by this run. */
	for (index = 0; index < target->group->count; index++) {
		member = target->group->members[index];
		if (member == target)
			continue;
		member->remade = 1;
		member->state = state;
		if (state != TARGET_DONE)
			continue;
		remade_time(member);
		member->failed = failed;

		/* A pattern rule may stand for more than its recipe makes. */
		if (!failed && target->group->by_pattern)
			warn_not_made(target, member);
	}
}

/*
 * Says, as GNU make does, that a pattern rule's recipe made a target but
 * not another one it stands for: that one is taken as made in this run.
 */
static void
warn_not_made(
	const struct target *target,
	const struct target *member)
{
	const struct recipe *recipe;
	long line;

	/* Only when the recipe ran, and made the one and not the other. */
	if (make_options.dry_run ||
	    !target->exists ||
	    member->exists)
		return;

	/* The place is the recipe's first line. */
	recipe = target->recipe;
	line = recipe->line;
	if (recipe->count > 0)
		line = recipe->line_numbers[0];

	/* The warning, after what make wrote so far. */
	fflush(stdout);
	fprintf(stderr, "%s:%ld: warning: pattern recipe did not update peer target '%s'.\n", recipe->file, line, member->name);
}

/*
 * Fills the automatic variables of a target's recipe: $@, $< (the
 * prerequisite of the implicit rule, or the first), $? (the newer
 * prerequisites), $^ (each once), $+ (all), $* and $|.
 */
static void
build_automatic(
	struct target *target,
	struct automatic *automatic,
	struct buffer *newer,
	struct buffer *unique,
	struct buffer *all,
	struct buffer *order_only)
{
	struct dependency *dependency;
	struct name_set ordinary;
	struct name_set ordered;
	const char *name;
	size_t count;
	int added;
	int is_new;

	/* The names in $^, and those in $|, of which there are no more than prerequisites. */
	count = 0;
	for (dependency = target->dependencies; dependency != NULL; dependency = dependency->next)
		count++;
	name_set_start(&ordinary, count);
	name_set_start(&ordered, count);

	/* Each prerequisite into the lists it belongs to. */
	automatic->first = NULL;
	for (dependency = target->dependencies; dependency != NULL; dependency = dependency->next) {
		name = file_of(dependency->target);
		if (dependency->order_only) {
			added = name_set_add(&ordered, name);
			if (added) {
				if (order_only->length > 0)
					buffer_add_char(order_only, ' ');
				buffer_add_string(order_only, name);
			}

			continue;
		}

		/* $< is the first ordinary prerequisite. */
		if (automatic->first == NULL)
			automatic->first = name;

		/* $+ keeps every one; $^ each once. */
		if (all->length > 0)
			buffer_add_char(all, ' ');
		buffer_add_string(all, name);
		added = name_set_add(&ordinary, name);
		if (!added)
			continue;
		if (unique->length > 0)
			buffer_add_char(unique, ' ');
		buffer_add_string(unique, name);

		/* $? the ones that are newer than the target. */
		is_new = is_newer(dependency->target, target);
		if (!is_new)
			continue;
		if (newer->length > 0)
			buffer_add_char(newer, ' ');
		buffer_add_string(newer, name);
	}

	/* The sets are done with. */
	free(ordinary.slots);
	free(ordered.slots);

	/* An implicit rule's prerequisite is $<. */
	if (target->implicit_first != NULL)
		automatic->first = file_of(target->implicit_first);

	/* Succeeded: the fields. */
	automatic->target = target->name;
	automatic->newer = buffer_text(newer);
	automatic->unique = buffer_text(unique);
	automatic->all = buffer_text(all);
	automatic->stem = target->stem;
	automatic->order_only = buffer_text(order_only);
}

/* Makes an empty set with room for a number of names. */
static void
name_set_start(
	struct name_set *set,
	size_t names)
{
	size_t index;

	/* At least twice as many slots as names. */
	set->count = 16U;
	while (set->count < names * 2U)
		set->count *= 2U;

	/* All of them free. */
	set->slots = make_malloc(set->count * sizeof(*set->slots));
	for (index = 0; index < set->count; index++)
		set->slots[index] = NULL;
}

/* Adds a name to a set; returns 0 when it was there already. */
static int
name_set_add(
	struct name_set *set,
	const char *name)
{
	const char *cursor;
	size_t slot;
	int compare;

	/* The slot of the name by a multiplicative hash of its bytes. */
	slot = 5381U;
	for (cursor = name; *cursor != '\0'; cursor++)
		slot = slot * 33U + (unsigned char)*cursor;
	slot &= set->count - 1U;

	/* From there on, up to the name or a free slot. */
	while (set->slots[slot] != NULL) {
		compare = strcmp(set->slots[slot], name);
		if (compare == 0)
			return 0;
		slot = (slot + 1U) & (set->count - 1U);
	}

	/* Succeeded: the name is new. */
	set->slots[slot] = name;
	return 1;
}

/*
 * Gives a target of an explicit rule its $*: its name without a known
 * suffix, as GNU make does, when an implicit rule did not set one.
 */
static void
explicit_stem(
	struct target *target)
{
	const char *dot;
	const char *slash;

	/* An implicit rule set it already. */
	if (target->stem != NULL)
		return;

	/* The name up to its last dot, when there is one after the last slash. */
	dot = strrchr(target->name, '.');
	slash = NULL;
	if (dot != NULL)
		slash = strchr(dot, '/');
	if (dot == NULL || slash != NULL) {
		target->stem = make_strdup("");
		return;
	}

	/* Succeeded. */
	target->stem = make_strndup(target->name, (size_t)(dot - target->name));
}

/* Returns the file of a target: where VPATH found it, or its name. */
static const char *
file_of(
	const struct target *target)
{
	/* Found elsewhere. */
	if (target->path != NULL)
		return target->path;

	/* Succeeded: its name. */
	return target->name;
}

/* Touches a target's file for -t, creating it when it is missing; returns 0 or 1. */
static int
touch_target(
	struct target *target)
{
	int descriptor;
	int error;

	/* The command it stands for, shown unless silent. */
	make_commands_started++;
	if (!make_options.silent) {
		printf("touch %s\n", target->name);
		fflush(stdout);
	}

	/* The file, created if needed, gets the time of now. */
	descriptor = open(target->name, O_WRONLY | O_CREAT, 0666);
	if (descriptor < 0) {
		make_message("touch %s: %s", target->name, strerror(errno));
		return 1;
	}

	/* The descriptor was only for creating it; the file may be new to a directory make read. */
	close(descriptor);
	dircache_flush();
	error = utimensat(AT_FDCWD, target->name, NULL, 0);
	if (error != 0) {
		make_message("touch %s: %s", target->name, strerror(errno));
		return 1;
	}

	/* Succeeded. */
	return 0;
}
