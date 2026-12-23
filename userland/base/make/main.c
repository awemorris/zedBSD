/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Maintains files from the rules of makefiles (POSIX XCU make, with the
 * GNU make features that automake's output and common packages use).
 *
 *	make [-BeiknqrRsStw] [-C dir] [-f makefile]... [-I dir] [-j [jobs]] [name=value]... [target]...
 *
 * The options also come from MAKEFLAGS, which a recursive make inherits
 * with the command line's variables, and which a makefile may add to for
 * this make too.  The makefiles are makefile, then Makefile, unless -f
 * names others; GNUmakefile is not read (it is GNU make's own).  -j runs
 * that many recipes at once (any number without a count), sharing them
 * with recursive makes through a jobserver as GNU make does.  The status
 * is 0, 1 when -q finds a target out of date, and 2 on an error.
 */

#include "make.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The options of this run. */
struct make_options make_options;

/* The level of this make among recursive ones, from MAKELEVEL. */
int make_level;

/*
 * The jobserver MAKEFLAGS named (the R,W of --jobserver-auth=R,W), or
 * NULL.  Set while the options are read, and handed to job_server_start.
 */
static char *jobserver_auth;

/*
 * Whether -j was given on this make's own command line (not in
 * MAKEFLAGS): such a make starts a jobserver of its own.  A -j that a
 * --jobserver-auth follows, as in $(MFLAGS), is that of the make above.
 */
static int jobs_on_command_line;

/*
 * Whether the options being read come from MAKEFLAGS, so that a -j there
 * is not taken for one on the command line, and a wrong option is skipped.
 */
static int reading_makeflags;

/*
 * MAKEOVERRIDES, MFLAGS and MAKEFLAGS as this make wrote them, to see
 * whether a makefile changed them.
 */
static char *written_overrides;
static char *written_mflags;
static char *written_makeflags;

/*
 * The built-in variables and rules, read before the makefiles unless -r
 * (the rules) or -R (the variables): POSIX's suffix rules in GNU make's
 * form, so that the commands they echo are the same.
 */
static const char builtin_variables[] =
	"AR = ar\n"
	"ARFLAGS = rv\n"
	"AS = as\n"
	"CC = cc\n"
	"CXX = c++\n"
	"CPP = $(CC) -E\n"
	"LEX = lex\n"
	"YACC = yacc\n"
	"RM = rm -f\n"
	"OUTPUT_OPTION = -o $@\n"
	"COMPILE.c = $(CC) $(CFLAGS) $(CPPFLAGS) $(TARGET_ARCH) -c\n"
	"LINK.c = $(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) $(TARGET_ARCH)\n"
	"COMPILE.cc = $(CXX) $(CXXFLAGS) $(CPPFLAGS) $(TARGET_ARCH) -c\n"
	"LINK.cc = $(CXX) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) $(TARGET_ARCH)\n"
	"COMPILE.s = $(AS) $(ASFLAGS) $(TARGET_MACH)\n"
	"COMPILE.S = $(CC) $(ASFLAGS) $(CPPFLAGS) $(TARGET_MACH) -c\n"
	"YACC.y = $(YACC) $(YFLAGS)\n"
	"LEX.l = $(LEX) $(LFLAGS) -t\n";
static const char builtin_rules[] =
	".SUFFIXES: .out .a .o .c .cc .C .cpp .cxx .s .S .sh .y .l .h\n"
	".c.o:\n\t$(COMPILE.c) $(OUTPUT_OPTION) $<\n"
	".c:\n\t$(LINK.c) $^ $(LOADLIBES) $(LDLIBS) -o $@\n"
	".cc.o:\n\t$(COMPILE.cc) $(OUTPUT_OPTION) $<\n"
	".cc:\n\t$(LINK.cc) $^ $(LOADLIBES) $(LDLIBS) -o $@\n"
	".cpp.o:\n\t$(COMPILE.cc) $(OUTPUT_OPTION) $<\n"
	".cpp:\n\t$(LINK.cc) $^ $(LOADLIBES) $(LDLIBS) -o $@\n"
	".C.o:\n\t$(COMPILE.cc) $(OUTPUT_OPTION) $<\n"
	".cxx.o:\n\t$(COMPILE.cc) $(OUTPUT_OPTION) $<\n"
	".s.o:\n\t$(COMPILE.s) -o $@ $<\n"
	".S.o:\n\t$(COMPILE.S) -o $@ $<\n"
	".y.c:\n\t$(YACC.y) $<\n\tmv -f y.tab.c $@\n"
	".l.c:\n\t@$(RM) $@\n\t$(LEX.l) $< > $@\n"
	".sh:\n\tcat $< >$@\n\tchmod a+x $@\n";

/*
 * What the command line (and MAKEFLAGS) asked for: the makefiles, the
 * directories to change to, the variables and the goals, in order.  It
 * lives for the whole run.
 */
struct request {
	char **makefiles;
	size_t makefile_count;
	char **directories;
	size_t directory_count;
	char **variables;
	size_t variable_count;
	char **goals;
	size_t goal_count;
};

/*
 * The request of this run while its makefiles are read, or NULL: then a
 * $(shell) follows a change of MAKEOVERRIDES, which MAKEFLAGS does by itself
 * once they all are.  It points into main().
 */
static const struct request *reading_request;

/* Set once the makefiles are read: a $(shell) from then on is one of a recipe. */
static int makefiles_read;

static void add_string(char ***list, size_t *count, const char *text);
static void read_makeflags(struct request *request, const char *flags);
static void reread_makeflags(struct request *request);
static const char *added_makeflags(const char *flags);
static void take_makefile_variables(struct request *request, const struct request *added);
static int has_variable(const struct request *request, size_t count, const char *assignment);
static void drop_repeated_variables(struct request *request);
static size_t variable_name_length(const char *assignment);
static void take_overrides(struct request *request, size_t started);
static char *value_now(const char *name);
static void take_makefile_jobs(int jobs);
static void forget_builtin_variables(void);
static char **split_makeflags(const char *text, size_t *count);
static void parse_arguments(int argc, char **argv, struct request *request);
static int read_option(const char *argument, const char *next, struct request *request);
static int long_option(const char *argument, const char *next, struct request *request);
static int short_options(const char *argument, const char *next, struct request *request);
static void take_jobserver(const char *value);
static int is_count(const char *argument);
static void set_jobs(const char *count);
static void usage(void);
static char *program_path(const char *argv0);
static void define_command_line(const struct request *request);
static void define_defaults(const char *make_path, const struct request *request);
static void define_makeflags(const struct request *request);
static struct variable *write_makeflags(const struct request *request);
static char *makeflags_value(const struct request *request, const char *added);
static char *shell_makeflags(void);
static void write_overrides(const struct request *request);
static void write_mflags(void);
static void add_options(struct buffer *flags);
static void add_option_letters(struct buffer *letters);
static void add_escaped(struct buffer *flags, const char *word);
static void read_makefiles(const struct request *request);
static void directory_message(const char *verb);
static int make_goals(const struct request *request);
static void remake_makefiles(char **argv, const char *make_path, const char *start_directory);
static int remake_one(const char *name, int must_exist, int missing);
static void restart(char **argv, const char *make_path, const char *start_directory);

/*
 * Runs make.
 */
int
main(
	int argc,
	char **argv)
{
	extern char **environ;
	struct request request;
	const char *level;
	const char *flags;
	char *make_path;
	char start_directory[4096];
	char *found;
	size_t index;
	int error;
	int failed;

	/* The end of each child reaches make, whatever the parent left set. */
	job_reset_child_signal();

	/* The level from a make above this one. */
	memset(&request, 0, sizeof(request));
	make_options.print_directory = -1;
	make_options.jobs = 1;
	level = getenv("MAKELEVEL");
	if (level != NULL)
		make_level = atoi(level);

	/* The options: MAKEFLAGS first, then the command line, which wins. */
	flags = getenv("MAKEFLAGS");
	read_makeflags(&request, flags);
	parse_arguments(argc - 1, argv + 1, &request);

	/* $(MAKE) is the program as run, made absolute when it is a relative path, before -C moves. */
	make_path = program_path(argv[0]);
	found = getcwd(start_directory, sizeof(start_directory));
	if (found == NULL)
		start_directory[0] = '\0';

	/* -C: each directory in turn. */
	for (index = 0; index < request.directory_count; index++) {
		error = chdir(request.directories[index]);
		if (error != 0)
			make_fatal("%s: %s", request.directories[index], strerror(errno));
	}

	/* The jobs, and the jobserver a recursive make shares. */
	job_server_start(jobserver_auth, jobs_on_command_line);

	/* The variables: the environment, the defaults, then the command line. */
	variable_import_environment(environ);
	define_defaults(make_path, &request);
	define_command_line(&request);
	drop_repeated_variables(&request);
	define_makeflags(&request);

	/* The built-in rules, then the makefiles. */
	if (!make_options.no_builtin_variables)
		read_builtin(builtin_variables);
	if (!make_options.no_builtin_rules)
		read_builtin(builtin_rules);
	reading_request = &request;
	read_makefiles(&request);
	reading_request = NULL;
	reread_makeflags(&request);
	rule_finish_reading();
	makefiles_read = 1;

	/* The makefiles themselves, and the missing includes, may have rules that remake them. */
	remake_makefiles(argv, make_path, start_directory);

	/* A recursive make, or -C, says where it works, unless -s is given. */
	if (make_options.print_directory < 0) {
		make_options.print_directory = 0;
		if (!make_options.silent && (make_level > 0 || request.directory_count > 0))
			make_options.print_directory = 1;
	}

	/* The message, when it applies. */
	if (make_options.print_directory)
		directory_message("Entering");

	/* The goals. */
	job_install_signals();
	failed = make_goals(&request);
	update_remove_intermediates();
	job_server_finish();
	if (make_options.print_directory)
		directory_message("Leaving");
	fflush(stdout);

	/* An error is status 2; -q with a target out of date is 1. */
	if (failed)
		return 2;
	if (make_question_failed)
		return 1;

	/* Succeeded. */
	free(make_path);
	return 0;
}

/*
 * Builds the environment of a $(shell) or a !=, as
 * variable_shell_environment() does.  While the makefiles are read one of
 * them may have changed MAKEOVERRIDES: MAKEFLAGS follows it in this
 * environment, so that a recursive make run here gets the variables that one
 * run by a recipe would.  The variable MAKEFLAGS stays as it is, for what is
 * read next and for reread_makeflags().  The caller frees the environment
 * with variable_free_environment().
 */
char **
make_shell_environment(
	void)
{
	char **environment;
	char *followed;

	/* What MAKEFLAGS is to be in this environment, when that is not what it is. */
	followed = shell_makeflags();

	/* The exported variables, with that in MAKEFLAGS; the environment has a copy of it. */
	environment = variable_shell_environment(followed, makefiles_read);
	free(followed);

	/* Succeeded: the environment. */
	return environment;
}

/* Appends a copy of a string to a list. */
static void
add_string(
	char ***list,
	size_t *count,
	const char *text)
{
	/* One more entry. */
	*list = make_realloc(*list, (*count + 1U) * sizeof(**list));
	(*list)[*count] = make_strdup(text);
	(*count)++;
}

/*
 * Takes the options and variables of a value of MAKEFLAGS (or NULL): a
 * first word of letters without a dash (GNU make's form), then options,
 * each of which may have its value in the next word, and name=value words.
 * A -- between them has no effect: a makefile that appends an option
 * (MAKEFLAGS += -r) leaves it after the variables.  Any other word is
 * skipped, as is an option that is wrong or that make does not have.  A -C
 * and a -f are for the make they were given to, and are not taken.
 */
static void
read_makeflags(
	struct request *request,
	const char *flags)
{
	struct request unused;
	char **words;
	char *letters;
	const char *next;
	const char *equals;
	size_t count;
	size_t index;
	size_t word;
	int compare;

	/* Nothing to read. */
	if (flags == NULL || flags[0] == '\0')
		return;
	words = split_makeflags(flags, &count);
	reading_makeflags = 1;

	/* Each word; what a -C and a -f name goes to unused, and stays allocated. */
	memset(&unused, 0, sizeof(unused));
	for (index = 0; index < count; index++) {
		word = index;
		next = NULL;
		if (word + 1U < count)
			next = words[word + 1U];
		compare = strcmp(words[word], "--");
		if (compare == 0)
			continue;

		/* An option, which may take the next word. */
		if (words[word][0] == '-') {
			index += (size_t)read_option(words[word], next, &unused);
			continue;
		}

		/* A variable has an =. */
		equals = strchr(words[word], '=');
		if (equals != NULL) {
			add_string(&request->variables, &request->variable_count, words[word]);
			continue;
		}

		/* The first word may be letters without their dash; any other is skipped. */
		if (word == 0) {
			letters = make_malloc(strlen(words[word]) + 2U);
			letters[0] = '-';
			strcpy(letters + 1, words[word]);
			index += (size_t)short_options(letters, next, &unused);
			free(letters);
		}
	}

	/* The words are done with. */
	reading_makeflags = 0;
	for (index = 0; index < count; index++)
		free(words[index]);
	free(words);
}

/*
 * Reads MAKEFLAGS again after the makefiles, which may have added options
 * to it (MAKEFLAGS += -r) or replaced it: they work in this make too, from
 * here on, unless the command line said otherwise.  Its variables are only
 * for recursive makes.  It is then written anew, so that what make was
 * started with stays in it whatever the makefiles put there.  What is
 * gathered of it stays allocated, as this is done once.
 */
static void
reread_makeflags(
	struct request *request)
{
	struct request added;
	struct make_options before;
	struct variable *variable;
	const char *text;
	char *flags;
	size_t started;

	/* Its value now, which may hold the options make was started with too; after undefine there is none. */
	flags = value_now("MAKEFLAGS");

	/* The options and the variables: of what was added alone, whose first word may be letters, or of a new value. */
	before = make_options;
	memset(&added, 0, sizeof(added));
	text = added_makeflags(flags);
	if (text == NULL)
		text = flags;
	read_makeflags(&added, text);

	/* -S does not take away a -k that make was started with. */
	if (before.keep_going)
		make_options.keep_going = 1;

	/* Nor does the makefile change whether the directory is written, when that was said. */
	if (before.print_directory >= 0)
		make_options.print_directory = before.print_directory;

	/* The number of jobs, which the jobserver has to follow. */
	if (make_options.jobs != before.jobs)
		take_makefile_jobs(before.jobs);

	/* The variables for a recursive make: those make was started with, as MAKEOVERRIDES has them now, then the new ones. */
	started = request->variable_count;
	take_makefile_variables(request, &added);
	take_overrides(request, started);
	drop_repeated_variables(request);

	/* All of it for a recursive make, unless the command line or an override set MAKEFLAGS. */
	variable = write_makeflags(request);
	if (flags == NULL)
		variable->export_state = 1;
	write_mflags();
	free(flags);

	/* The built-in rules were read before the makefiles: a new -r takes them away. */
	if (make_options.no_builtin_rules && !before.no_builtin_rules)
		rule_forget_builtin();

	/* So does a new -R with the built-in variables. */
	if (make_options.no_builtin_variables && !before.no_builtin_variables)
		forget_builtin_variables();
}

/*
 * Returns what a makefile added to a value of MAKEFLAGS (or NULL) after the
 * one that this make wrote, or NULL when it did more to it than add.
 */
static const char *
added_makeflags(
	const char *flags)
{
	const char *added;
	size_t length;
	int compare;

	/* No value has nothing of this make's. */
	if (flags == NULL)
		return NULL;

	/* The value starts with the one that was written. */
	length = strlen(written_makeflags);
	compare = strncmp(flags, written_makeflags, length);
	if (compare != 0)
		return NULL;

	/* Another word comes after it, or nothing. */
	added = flags + length;
	if (length > 0 && added[0] != '\0' && added[0] != ' ')
		return NULL;

	/* Succeeded: what is after it. */
	return added;
}

/*
 * Adds the variables that a makefile put into MAKEFLAGS to those make was
 * started with, for a recursive make.  One of the same name as one of
 * those is that one, or yields to it.
 */
static void
take_makefile_variables(
	struct request *request,
	const struct request *added)
{
	size_t started;
	size_t index;
	int known;

	/* Each one, against those make was started with: a new name joins them. */
	started = request->variable_count;
	for (index = 0; index < added->variable_count; index++) {
		known = has_variable(request, started, added->variables[index]);
		if (!known)
			add_string(&request->variables, &request->variable_count, added->variables[index]);
	}
}

/* Tests whether one of the first count variables of a request has the name of an assignment. */
static int
has_variable(
	const struct request *request,
	size_t count,
	const char *assignment)
{
	size_t index;
	size_t length;
	size_t other_length;
	int compare;

	/* Each of them. */
	length = variable_name_length(assignment);
	for (index = 0; index < count; index++) {
		other_length = variable_name_length(request->variables[index]);
		if (other_length != length)
			continue;
		compare = strncmp(assignment, request->variables[index], length);
		if (compare == 0)
			return 1;
	}

	/* None has it. */
	return 0;
}

/*
 * Leaves of the variables of the same name only the last, which is the one
 * that counts: else the list would grow with each recursive make that sets
 * one again.  All stay when one is set with := and a reference in its value,
 * which may be to one that is replaced after it.
 */
static void
drop_repeated_variables(
	struct request *request)
{
	const char *assignment;
	const char *dollar;
	size_t index;
	size_t later;
	size_t kept;
	size_t length;
	size_t later_length;
	int compare;

	/* A value that was expanded in its turn. */
	for (index = 0; index < request->variable_count; index++) {
		assignment = request->variables[index];
		length = variable_name_length(assignment);
		dollar = strchr(assignment + length, '$');
		if (assignment[length] == ':' && dollar != NULL)
			return;
	}

	/* Each one that none of the same name follows. */
	kept = 0;
	for (index = 0; index < request->variable_count; index++) {
		assignment = request->variables[index];
		length = variable_name_length(assignment);
		for (later = index + 1U; later < request->variable_count; later++) {
			later_length = variable_name_length(request->variables[later]);
			if (later_length != length)
				continue;
			compare = strncmp(assignment, request->variables[later], length);
			if (compare == 0)
				break;
		}

		/* It moves up over those that go, which stay allocated. */
		if (later == request->variable_count) {
			request->variables[kept] = request->variables[index];
			kept++;
		}
	}

	/* The list is what was kept. */
	request->variable_count = kept;
}

/* Returns the length of the name in name=value, name:=value or name::=value. */
static size_t
variable_name_length(
	const char *assignment)
{
	size_t length;

	/* The name ends at the operator. */
	length = strcspn(assignment, "=");
	if (length > 0 && assignment[length - 1U] == ':')
		length--;
	if (length > 0 && assignment[length] == ':' && assignment[length - 1U] == ':')
		length--;

	/* Succeeded. */
	return length;
}

/*
 * Puts the variables of MAKEOVERRIDES in the place of those make was
 * started with, the first of the request, when a makefile changed it: one
 * that emptied it, or took it away with undefine, hands none on.  With
 * .POSIX it does not matter, as in GNU make.  What is no variable in it is
 * skipped.
 */
static void
take_overrides(
	struct request *request,
	size_t started)
{
	struct request taken;
	char **words;
	char *value;
	const char *equals;
	size_t count;
	size_t index;
	int compare;

	/* POSIX has no such variable. */
	if (make_posix)
		return;

	/* Its value now; the one this make wrote is what the request says. */
	value = value_now("MAKEOVERRIDES");
	if (value == NULL)
		value = make_strdup("");
	compare = strcmp(value, written_overrides);
	if (compare == 0) {
		free(value);
		return;
	}

	/* Its variables. */
	memset(&taken, 0, sizeof(taken));
	words = split_makeflags(value, &count);
	for (index = 0; index < count; index++) {
		equals = strchr(words[index], '=');
		if (equals != NULL && words[index][0] != '-')
			add_string(&taken.variables, &taken.variable_count, words[index]);
		free(words[index]);
	}

	/* Those a makefile added to MAKEFLAGS stay after them. */
	for (index = started; index < request->variable_count; index++)
		add_string(&taken.variables, &taken.variable_count, request->variables[index]);

	/* The request has them; what it had stays allocated, as this is done once. */
	request->variables = taken.variables;
	request->variable_count = taken.variable_count;
	free(words);
	free(value);
}

/*
 * Returns a copy of the value of MAKEFLAGS, MAKEOVERRIDES or .DEFAULT_GOAL
 * as it is now, or NULL when there is no such variable.  A makefile may
 * have made it a recursive variable.  Else it is not to be expanded: a
 * command line's variable in it, as A=$(B), is a word.
 */
static char *
value_now(
	const char *name)
{
	struct expansion context;
	struct variable *variable;
	struct buffer reference;
	char *value;

	/* The variable. */
	variable = variable_lookup(&make_global_scope, name, strlen(name));
	if (variable == NULL)
		return NULL;

	/* Its text as it is. */
	if (variable->flavor != FLAVOR_RECURSIVE) {
		value = make_strdup(variable->value);
		return value;
	}

	/* What a reference to a recursive one expands to; its value may assign to the variable. */
	memset(&reference, 0, sizeof(reference));
	buffer_add_string(&reference, "$(");
	buffer_add_string(&reference, name);
	buffer_add_char(&reference, ')');
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = NULL;
	context.line = 0;
	value = expand(&context, reference.text);
	free(reference.text);

	/* Succeeded. */
	return value;
}

/*
 * Takes a -j that a makefile put into MAKEFLAGS.  jobs is the number
 * before it, which stays when the command line or the make above gave it.
 */
static void
take_makefile_jobs(
	int jobs)
{
	/* A number that was given before wins. */
	if (jobs != 1 || jobs_on_command_line) {
		make_options.jobs = jobs;
		return;
	}

	/* A jobserver, for more than one job; recursive makes find it through MAKEFLAGS. */
	job_server_start(NULL, 0);
}

/*
 * Empties the built-in variables that no makefile, environment or command
 * line replaced, for a -R read after them.
 */
static void
forget_builtin_variables(
	void)
{
	struct variable *variable;
	const char *line;
	const char *end;

	/* Each line of the text is a name, " = " and a value. */
	for (line = builtin_variables;
	     *line != '\0';
	     line = strchr(line, '\n') + 1) {
		/* The variable of that name, which may be a makefile's by now. */
		end = strchr(line, ' ');
		variable = variable_lookup(&make_global_scope, line, (size_t)(end - line));
		if (variable != NULL && variable->origin == ORIGIN_DEFAULT)
			variable->value[0] = '\0';
	}
}

/* Splits MAKEFLAGS at blanks, a backslash keeping the character after it in the word. */
static char **
split_makeflags(
	const char *text,
	size_t *count)
{
	struct buffer word;
	const char *cursor;
	char **words;
	int in_word;

	/* Each character. */
	words = NULL;
	*count = 0;
	memset(&word, 0, sizeof(word));
	in_word = 0;
	for (cursor = text; ; cursor++) {
		if (*cursor == '\0' || *cursor == ' ' || *cursor == '\t') {
			if (in_word) {
				words = make_realloc(words, (*count + 1U) * sizeof(*words));
				words[*count] = buffer_finish(&word);
				(*count)++;
				in_word = 0;
			}

			/* The end of the text ends the last word. */
			if (*cursor == '\0')
				break;
			continue;
		}

		/* A backslash keeps the next character, blanks included. */
		if (*cursor == '\\' && cursor[1] != '\0')
			cursor++;
		buffer_add_char(&word, *cursor);
		in_word = 1;
	}

	/* Succeeded. */
	return words;
}

/* Reads command-line arguments: options, name=value, and goals. */
static void
parse_arguments(
	int argc,
	char **argv,
	struct request *request)
{
	const char *next;
	const char *equals;
	int index;
	int options_ended;
	int compare;

	/* Each argument; -- ends the options. */
	options_ended = 0;
	for (index = 0; index < argc; index++) {
		next = NULL;
		if (index + 1 < argc)
			next = argv[index + 1];
		compare = strcmp(argv[index], "--");
		if (compare == 0 && !options_ended) {
			options_ended = 1;
			continue;
		}

		/* An option, which may take the next argument. */
		if (!options_ended && argv[index][0] == '-' && argv[index][1] != '\0') {
			index += read_option(argv[index], next, request);
			continue;
		}

		/* A variable, or a goal. */
		equals = strchr(argv[index], '=');
		if (equals != NULL) {
			add_string(&request->variables, &request->variable_count, argv[index]);
		} else {
			add_string(&request->goals, &request->goal_count, argv[index]);
		}
	}
}

/*
 * Reads an option, or a word of one-letter options, that starts with a
 * dash; returns 1 when it took the next argument as its value.
 */
static int
read_option(
	const char *argument,
	const char *next,
	struct request *request)
{
	int used;

	/* Two dashes start a long option. */
	if (argument[1] == '-') {
		used = long_option(argument, next, request);
	} else {
		used = short_options(argument, next, request);
	}

	/* Reports whether the next argument was taken. */
	return used;
}

/*
 * Reads a long option (--name or --name=value); returns 1 when it took
 * the next argument as its value.
 */
static int
long_option(
	const char *argument,
	const char *next,
	struct request *request)
{
	static const char *const flags[] = {
		"--silent", "--quiet", "--keep-going", "--ignore-errors", "--just-print",
		"--dry-run", "--recon", "--question", "--touch", "--environment-overrides",
		"--no-builtin-rules", "--no-builtin-variables", "--print-directory",
		"--no-print-directory", "--no-keep-going", "--stop", "--always-make"
	};
	static const char letters[] = "sskinnnqterRwxSSB";
	const char *equals;
	const char *value;
	char option[3];
	size_t name_length;
	size_t index;
	int compare;
	int took_next;
	int is_file;

	/* A flag spelled out is its letter ('x' stands for --no-print-directory). */
	for (index = 0; index < sizeof(flags) / sizeof(flags[0]); index++) {
		compare = strcmp(argument, flags[index]);
		if (compare != 0)
			continue;
		if (letters[index] == 'x') {
			make_options.print_directory = 0;
			return 0;
		}

		/* Any other flag is its letter. */
		option[0] = '-';
		option[1] = letters[index];
		option[2] = '\0';
		short_options(option, NULL, request);
		return 0;
	}

	/* An option with a value, after = or as the next argument. */
	equals = strchr(argument, '=');
	took_next = 0;
	value = NULL;
	name_length = strlen(argument);
	if (equals != NULL) {
		value = equals + 1;
		name_length = (size_t)(equals - argument);
	}

	/* --jobs, with its count after = or as the next argument; alone, any number of jobs. */
	compare = strncmp(argument, "--jobs", name_length);
	if (compare == 0 && name_length == 6) {
		if (value == NULL && is_count(next)) {
			set_jobs(next);
			return 1;
		}

		/* The count after the =, or none. */
		set_jobs(value);
		return 0;
	}

	/* The jobserver of the make above (--jobserver-fds is its older name). */
	compare = strncmp(argument, "--jobserver-auth", name_length);
	if (compare == 0 && name_length == 16 && value != NULL) {
		take_jobserver(value);
		return 0;
	}

	/* The older name of the same option. */
	compare = strncmp(argument, "--jobserver-fds", name_length);
	if (compare == 0 && name_length == 15 && value != NULL) {
		take_jobserver(value);
		return 0;
	}

	/* --file, --makefile, --directory, --include-dir. */
	if (value == NULL) {
		value = next;
		took_next = 1;
	}

	/* MAKEFLAGS may hold options of other makes: one without a value is skipped. */
	if (value == NULL && reading_makeflags)
		return 0;

	/* On the command line it needs a value and has none. */
	if (value == NULL)
		usage();

	/* --file and --makefile. */
	is_file = 0;
	compare = strncmp(argument, "--file", name_length);
	if (compare == 0 && name_length == 6)
		is_file = 1;
	compare = strncmp(argument, "--makefile", name_length);
	if (compare == 0 && name_length == 10)
		is_file = 1;
	if (is_file) {
		add_string(&request->makefiles, &request->makefile_count, value);
		return took_next;
	}

	/* --directory. */
	compare = strncmp(argument, "--directory", name_length);
	if (compare == 0 && name_length == 11) {
		add_string(&request->directories, &request->directory_count, value);
		return took_next;
	}

	/* --include-dir. */
	compare = strncmp(argument, "--include-dir", name_length);
	if (compare == 0 && name_length == 13) {
		read_add_include_directory(value);
		return took_next;
	}

	/* Anything else: wrong, but skipped in MAKEFLAGS. */
	if (!reading_makeflags)
		usage();

	/* Succeeded: no argument was taken. */
	return 0;
}

/*
 * Reads a word of one-letter options; returns 1 when the last of them
 * took the next argument as its value (-f file, -C dir, -I dir, -j n).
 */
static int
short_options(
	const char *argument,
	const char *next,
	struct request *request)
{
	const char *letter;
	const char *value;

	/* Each letter. */
	for (letter = argument + 1; *letter != '\0'; letter++) {
		/* Chooses the option by its letter. */
		switch (*letter) {
		case 'B':
			make_options.always_make = 1;
			break;
		case 'e':
			make_options.environment_overrides = 1;
			break;
		case 'i':
			make_options.ignore_errors = 1;
			break;
		case 'k':
			make_options.keep_going = 1;
			break;
		case 'S':
			make_options.keep_going = 0;
			break;
		case 'n':
			make_options.dry_run = 1;
			break;
		case 'q':
			make_options.question = 1;
			break;
		case 'r':
			make_options.no_builtin_rules = 1;
			break;
		case 'R':
			/* The built-in rules are of no use without the variables. */
			make_options.no_builtin_variables = 1;
			make_options.no_builtin_rules = 1;
			break;
		case 's':
			make_options.silent = 1;
			break;
		case 't':
			make_options.touch = 1;
			break;
		case 'w':
			make_options.print_directory = 1;
			break;
		case 'j':
			/* -j with its count in the word, as the next argument, or none. */
			if (letter[1] != '\0') {
				set_jobs(letter + 1);
				return 0;
			}

			/* A count in the next argument is taken with it. */
			if (is_count(next)) {
				set_jobs(next);
				return 1;
			}

			/* -j alone is any number of jobs. */
			set_jobs(NULL);
			return 0;
		case 'f':
		case 'C':
		case 'I':
			/* The value is the rest of the word, or the next argument. */
			value = letter + 1;
			if (*value == '\0')
				value = next;
			if (value == NULL && reading_makeflags)
				return 0;
			if (value == NULL)
				usage();
			if (*letter == 'f')
				add_string(&request->makefiles, &request->makefile_count, value);
			if (*letter == 'C')
				add_string(&request->directories, &request->directory_count, value);
			if (*letter == 'I')
				read_add_include_directory(value);
			if (letter[1] == '\0')
				return 1;
			return 0;
		case 'E':
		case 'O':
		case 'W':
		case 'l':
		case 'o':
			/* Options of GNU make with a value: in MAKEFLAGS the rest of the word is skipped as it. */
			if (!reading_makeflags)
				usage();
			return 0;
		default:
			/* Unknown: wrong, but only this letter is skipped in MAKEFLAGS. */
			if (!reading_makeflags)
				usage();
			break;
		}
	}

	/* Succeeded: no argument was taken. */
	return 0;
}

/*
 * Takes the jobserver of the make above.  On the command line ($(MAKE)
 * $(MFLAGS)) the -j before it is of that make too.
 */
static void
take_jobserver(
	const char *value)
{
	/* The last one counts. */
	free(jobserver_auth);
	jobserver_auth = make_strdup(value);

	/* The -j before it asks for no jobserver of this make's own. */
	if (!reading_makeflags)
		jobs_on_command_line = 0;
}

/* Tests whether an argument (or NULL) starts as the count of -j does, with a digit. */
static int
is_count(
	const char *argument)
{
	/* No argument is no count. */
	if (argument == NULL)
		return 0;

	/* A digit starts a count. */
	if (argument[0] >= '0' && argument[0] <= '9')
		return 1;

	/* Anything else does not. */
	return 0;
}

/*
 * Takes the count of -j: a positive number, or NULL for any number of
 * jobs.  A count on this make's own command line (not from MAKEFLAGS)
 * gives it a jobserver of its own.  A wrong one in MAKEFLAGS is skipped.
 */
static void
set_jobs(
	const char *count)
{
	char *end;
	long value;

	/* Notes a -j of this make's own command line. */
	if (!reading_makeflags)
		jobs_on_command_line = 1;

	/* No count: no limit. */
	if (count == NULL) {
		make_options.jobs = 0;
		return;
	}

	/* A count, which must be a number from 1 to 4096. */
	value = strtol(count, &end, 10);
	if (end == count ||
	    *end != '\0' ||
	    value < 1 ||
	    value > 4096) {
		if (reading_makeflags)
			return;
		usage();
	}

	/* Succeeded: the count is the limit. */
	make_options.jobs = (int)value;
}

/* Reports the usage and ends make. */
static void
usage(
	void)
{
	/* The form. */
	fprintf(stderr, "usage: make [-BeiknqrRsStw] [-C dir] [-f makefile]... [-I dir] [-j [jobs]] [name=value]... [target]...\n");
	exit(2);
}

/* Returns $(MAKE): argv[0], made absolute when it is a relative path. */
static char *
program_path(
	const char *argv0)
{
	struct buffer path;
	char directory[4096];
	const char *slash;
	char *found;

	/* A name without a slash is found on PATH by whoever runs it; an absolute one is ready. */
	slash = strchr(argv0, '/');
	if (slash == NULL || argv0[0] == '/')
		return make_strdup(argv0);

	/* A relative path, after the current directory. */
	found = getcwd(directory, sizeof(directory));
	if (found == NULL)
		return make_strdup(argv0);

	/* Succeeded. */
	memset(&path, 0, sizeof(path));
	buffer_add_string(&path, directory);
	buffer_add_char(&path, '/');
	buffer_add_string(&path, argv0);
	return buffer_finish(&path);
}

/* Defines the variables of the command line (and MAKEFLAGS), which override the makefiles. */
static void
define_command_line(
	const struct request *request)
{
	struct expansion context;
	struct variable *variable;
	enum assign_kind kind;
	const char *equals;
	char *name;
	size_t index;
	size_t length;

	/* Each name=value (name:=value and name::=value too), later ones winning. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = NULL;
	context.line = 0;
	for (index = 0; index < request->variable_count; index++) {
		equals = strchr(request->variables[index], '=');
		length = variable_name_length(request->variables[index]);
		kind = ASSIGN_RECURSIVE;
		if (request->variables[index][length] == ':')
			kind = ASSIGN_SIMPLE;

		/* The name before the operator. */
		name = make_strndup(request->variables[index], length);
		variable_assign(&make_global_variables, name, equals + 1, kind, ORIGIN_COMMAND_LINE, &context);
		variable = variable_lookup(&make_global_scope, name, length);
		if (variable != NULL) {
			variable->export_state = 0;
			variable->command_line = 1;
		}

		/* The next one. */
		free(name);
	}
}

/*
 * Defines the variables make gives every makefile: MAKE, SHELL,
 * MAKELEVEL, CURDIR and MAKECMDGOALS.  MAKE_VERSION is not defined: this
 * make does not claim to be GNU make.
 */
static void
define_defaults(
	const char *make_path,
	const struct request *request)
{
	struct buffer goals;
	struct variable *variable;
	char directory[4096];
	char level[32];
	char *found;
	size_t index;

	/* The program, the shell and the level. */
	variable_set_value(&make_global_variables, "MAKE", make_path, FLAVOR_RECURSIVE, ORIGIN_DEFAULT);
	variable_set_value(&make_global_variables, "SHELL", "/bin/sh", FLAVOR_RECURSIVE, ORIGIN_DEFAULT);
	snprintf(level, sizeof(level), "%d", make_level);
	variable = variable_set_value(&make_global_variables, "MAKELEVEL", level, FLAVOR_SIMPLE, ORIGIN_ENVIRONMENT);
	variable->export_state = 1;

	/* How often this make started again is of no use to the others. */
	variable = variable_lookup(&make_global_scope, "MAKE_RESTARTS", 13);
	if (variable != NULL)
		variable->export_state = -1;

	/* The directory make works in, after -C. */
	found = getcwd(directory, sizeof(directory));
	if (found != NULL)
		variable_set_value(&make_global_variables, "CURDIR", directory, FLAVOR_SIMPLE, ORIGIN_FILE);

	/* The goals of the command line. */
	memset(&goals, 0, sizeof(goals));
	for (index = 0; index < request->goal_count; index++) {
		if (index > 0)
			buffer_add_char(&goals, ' ');
		buffer_add_string(&goals, request->goals[index]);
	}

	/* $(MAKECMDGOALS). */
	variable_set_value(&make_global_variables, "MAKECMDGOALS", buffer_text(&goals), FLAVOR_SIMPLE, ORIGIN_DEFAULT);
	free(goals.text);
}

/*
 * Defines MAKEFLAGS for a recursive make, and for the makefiles its two
 * parts: MFLAGS, the options, and MAKEOVERRIDES, the variables.
 */
static void
define_makeflags(
	const struct request *request)
{
	struct variable *variable;

	/* MAKEFLAGS goes to every recipe's environment. */
	variable = write_makeflags(request);
	variable->export_state = 1;

	/* The other two stay in make. */
	write_mflags();
	write_overrides(request);
}

/*
 * Writes MAKEOVERRIDES: the variables of the command line, those that came
 * through MAKEFLAGS first, each a word as MAKEFLAGS has it.
 */
static void
write_overrides(
	const struct request *request)
{
	struct buffer overrides;
	size_t index;

	/* Each variable. */
	memset(&overrides, 0, sizeof(overrides));
	for (index = 0; index < request->variable_count; index++) {
		if (index > 0)
			buffer_add_char(&overrides, ' ');
		add_escaped(&overrides, request->variables[index]);
	}

	/* The value, as a makefile would set it, and a copy to see whether one changes it. */
	written_overrides = buffer_finish(&overrides);
	variable_set_value(&make_global_variables, "MAKEOVERRIDES", written_overrides, FLAVOR_SIMPLE, ORIGIN_FILE);
}

/*
 * Writes MFLAGS from the options as they are now: MAKEFLAGS without the
 * variables, as words that start with a dash, for makefiles that hand it to
 * a recursive make themselves.  One that a makefile set stays.
 */
static void
write_mflags(
	void)
{
	struct buffer options;
	struct buffer flags;
	const struct variable *variable;
	const char *text;
	int compare;

	/* What a makefile put there after this make wrote it, or its undefine. */
	variable = variable_lookup(&make_global_scope, "MFLAGS", 6);
	if (written_mflags != NULL) {
		if (variable == NULL)
			return;
		compare = strcmp(variable->value, written_mflags);
		if (compare != 0)
			return;
	}

	/* The options; without letters they start with a blank and a dash. */
	memset(&options, 0, sizeof(options));
	add_options(&options);
	text = buffer_text(&options);
	memset(&flags, 0, sizeof(flags));
	if (text[0] == ' ') {
		text++;
	} else if (text[0] != '\0') {
		buffer_add_char(&flags, '-');
	}

	/* The value, as a makefile would set it, and a copy to see whether one changes it. */
	buffer_add_string(&flags, text);
	free(options.text);
	free(written_mflags);
	written_mflags = buffer_finish(&flags);
	variable_set_value(&make_global_variables, "MFLAGS", written_mflags, FLAVOR_SIMPLE, ORIGIN_FILE);
}

/* Adds the letters of the options that a recursive make should share. */
static void
add_option_letters(
	struct buffer *letters)
{
	/* Each option that is set, in the order of the letters. */
	if (make_options.always_make)
		buffer_add_char(letters, 'B');
	if (make_options.environment_overrides)
		buffer_add_char(letters, 'e');
	if (make_options.ignore_errors)
		buffer_add_char(letters, 'i');
	if (make_options.keep_going)
		buffer_add_char(letters, 'k');
	if (make_options.dry_run)
		buffer_add_char(letters, 'n');
	if (make_options.question)
		buffer_add_char(letters, 'q');
	if (make_options.no_builtin_rules)
		buffer_add_char(letters, 'r');
	if (make_options.no_builtin_variables)
		buffer_add_char(letters, 'R');
	if (make_options.silent)
		buffer_add_char(letters, 's');
	if (make_options.touch)
		buffer_add_char(letters, 't');
	if (make_options.print_directory > 0)
		buffer_add_char(letters, 'w');
}

/*
 * Writes MAKEFLAGS from the options as they are now and the variables of the
 * request.  Returns the variable, which keeps its value if the command line,
 * an override or -e set it.
 */
static struct variable *
write_makeflags(
	const struct request *request)
{
	struct variable *variable;
	char *value;

	/* The value, as a makefile would set it, and a copy to see whether one changes it. */
	value = makeflags_value(request, "");
	variable = variable_set_value(&make_global_variables,
				      "MAKEFLAGS",
				      value,
				      FLAVOR_SIMPLE,
				      ORIGIN_FILE);
	free(written_makeflags);
	written_makeflags = value;

	/* Succeeded. */
	return variable;
}

/*
 * Returns a value of MAKEFLAGS, to be freed: the letters of the options
 * without a dash, then the other options, then " -- " and the variables of
 * the request, with blanks and backslashes escaped, then what a makefile
 * added to the value (added, empty for none), where a += leaves it.
 */
static char *
makeflags_value(
	const struct request *request,
	const char *added)
{
	struct buffer flags;
	const char *equals;
	char *value;
	size_t length;
	size_t index;
	int known;

	/* The options. */
	memset(&flags, 0, sizeof(flags));
	add_options(&flags);

	/* The variables. */
	if (request->variable_count > 0)
		buffer_add_string(&flags, " --");
	for (index = 0; index < request->variable_count; index++) {
		buffer_add_char(&flags, ' ');
		add_escaped(&flags, request->variables[index]);
	}

	/* What was added, after a blank.  Letters that start it get a dash, as they are no first word here. */
	added += strspn(added, " ");
	length = strcspn(added, " =");
	if (added[0] != '\0')
		buffer_add_char(&flags, ' ');
	if (length > 0 && added[0] != '-' && added[length] != '=')
		buffer_add_char(&flags, '-');
	buffer_add_string(&flags, added);

	/* An added variable does not count when make was started with one of its name: that comes again. */
	equals = strchr(added, '=');
	for (index = 0; equals != NULL && index < request->variable_count; index++) {
		known = has_variable(reading_request, reading_request->variable_count, request->variables[index]);
		if (known) {
			buffer_add_string(&flags, " -- ");
			add_escaped(&flags, request->variables[index]);
		}
	}

	/* Succeeded: the text, empty without either. */
	value = buffer_finish(&flags);
	return value;
}

/*
 * Returns what MAKEFLAGS is to be, to be freed, in the environment of a
 * $(shell) run while the makefiles are read, or NULL for what it is: when a
 * makefile did more to MAKEFLAGS than add to it.
 */
static char *
shell_makeflags(
	void)
{
	struct request taken;
	struct variable *overrides;
	struct variable *flags;
	const char *added;
	char *followed;
	size_t index;
	int in_shell;

	/* Only while the makefiles are read. */
	if (reading_request == NULL)
		return NULL;

	/* What is expanded for an environment already has what that one has. */
	in_shell = variable_in_shell_environment();
	if (in_shell)
		return NULL;

	/* A MAKEOVERRIDES that is being expanded has no value yet. */
	overrides = variable_lookup(&make_global_scope, "MAKEOVERRIDES", 13);
	if (overrides != NULL && overrides->expanding)
		return NULL;

	/*
	 * Its variables in the place of those of a copy of the request.  What it
	 * expands is for this environment: a variable that needs itself there has
	 * the value make was started with.
	 */
	taken = *reading_request;
	variable_shell_need_begin();
	take_overrides(&taken, taken.variable_count);
	variable_shell_need_end();

	/* What a makefile added to the value this make wrote stays; a value that was replaced is left as it is. */
	added = NULL;
	flags = variable_lookup(&make_global_scope, "MAKEFLAGS", 9);
	if (flags != NULL && flags->flavor == FLAVOR_SIMPLE)
		added = added_makeflags(flags->value);

	/* MAKEFLAGS with the variables of the copy, then what was added, where a += leaves it. */
	followed = NULL;
	if (added != NULL)
		followed = makeflags_value(&taken, added);

	/* The list of the copy is done with, unless it is still the request's own. */
	if (taken.variables == reading_request->variables)
		return followed;
	for (index = 0; index < taken.variable_count; index++)
		free(taken.variables[index]);
	free(taken.variables);

	/* Succeeded: the value, or NULL. */
	return followed;
}

/*
 * Adds the options as they are now in the form of MAKEFLAGS: the letters
 * without a dash, then each other option with a blank before it.
 */
static void
add_options(
	struct buffer *flags)
{
	const char *directory;
	const char *jobs;
	size_t index;

	/* The letters, then the jobs. */
	add_option_letters(flags);
	jobs = job_server_flags();
	if (jobs[0] != '\0') {
		buffer_add_char(flags, ' ');
		buffer_add_string(flags, jobs);
	}

	/* The directories of -I, in their order. */
	for (index = 0; ; index++) {
		directory = read_include_directory(index);
		if (directory == NULL)
			break;
		buffer_add_string(flags, " -I");
		add_escaped(flags, directory);
	}

	/* --no-print-directory, which has no letter. */
	if (make_options.print_directory == 0)
		buffer_add_string(flags, " --no-print-directory");
}

/* Adds a word of MAKEFLAGS with a backslash before each blank and backslash of it. */
static void
add_escaped(
	struct buffer *flags,
	const char *word)
{
	const char *cursor;

	/* Each character, as split_makeflags() reads it back. */
	for (cursor = word; *cursor != '\0'; cursor++) {
		if (*cursor == ' ' || *cursor == '\t' || *cursor == '\\')
			buffer_add_char(flags, '\\');
		buffer_add_char(flags, *cursor);
	}
}

/* Reads the makefiles -f named, or makefile, or else Makefile. */
static void
read_makefiles(
	const struct request *request)
{
	size_t index;
	int found;

	/* The ones -f named, each of which must exist. */
	if (request->makefile_count > 0) {
		for (index = 0; index < request->makefile_count; index++)
			read_makefile(request->makefiles[index], 1);
		return;
	}

	/* Otherwise the first of the usual names that is there. */
	found = read_makefile("makefile", 0);
	if (found)
		return;

	/* Makefile, when makefile is not there; neither being there is not yet an error. */
	read_makefile("Makefile", 0);
}

/*
 * Brings the makefiles that were read, and the include files that were
 * missing, up to date before the goals (-n, -q and -t do not stop this,
 * as in GNU make).  When any of them changed, make starts again so that
 * it reads them as they are now.  -B makes them again only before that, or
 * it would never end.
 */
static void
remake_makefiles(
	char **argv,
	const char *make_path,
	const char *start_directory)
{
	struct make_options saved;
	struct variable *list;
	const char *restarts;
	const char *cursor;
	const char *word;
	char **missing;
	char *makefiles;
	char *name;
	int *must_exist;
	size_t missing_count;
	size_t length;
	size_t index;
	int changed;
	int any_changed;

	/* The updates run whatever -n, -q and -t say. */
	saved = make_options;
	make_options.dry_run = 0;
	make_options.question = 0;
	make_options.touch = 0;
	any_changed = 0;

	/* Nor does -B count after make started again. */
	restarts = getenv("MAKE_RESTARTS");
	if (restarts != NULL)
		make_options.always_make = 0;

	/* The makefiles that were read: a copy, as a recipe may assign to the variable. */
	list = variable_lookup(&make_global_scope, "MAKEFILE_LIST", 13);
	if (list != NULL) {
		makefiles = make_strdup(list->value);
	} else {
		makefiles = make_strdup("");
	}

	/* Each of them. */
	cursor = makefiles;
	for (;;) {
		word = make_next_word(&cursor, &length);
		if (word == NULL)
			break;
		name = make_strndup(word, length);
		changed = remake_one(name, 1, 0);
		if (changed)
			any_changed = 1;
		free(name);
	}

	/* The copy is done with. */
	free(makefiles);

	/* Each include file that was not there. */
	read_remake_list(&missing, &must_exist, &missing_count);
	for (index = 0; index < missing_count; index++) {
		changed = remake_one(missing[index], must_exist[index], 1);
		if (changed)
			any_changed = 1;
	}

	/* The options are as the command line gave them again. */
	make_options = saved;

	/* A makefile that changed is read again, by a new start. */
	if (any_changed) {
		update_remove_intermediates();
		restart(argv, make_path, start_directory);
	}
}

/*
 * Brings one makefile up to date; returns 1 when its file changed.  A
 * missing include with no rule to make it ends make when it must exist.
 */
static int
remake_one(
	const char *name,
	int must_exist,
	int missing)
{
	struct target *target;
	struct goal goal;
	long long seconds;
	long nanoseconds;
	int existed;
	int found;
	int present;
	int failed;
	int compare;

	/* Standard input is not a file to remake. */
	compare = strcmp(name, "-");
	if (compare == 0)
		return 0;

	/* A makefile no rule names is as it is; a missing one may still have an implicit rule. */
	target = target_enter(name);
	present = target_has_recipe(target);
	if (!target->is_target && !present) {
		found = 0;
		if (missing)
			found = rule_find_implicit(target);
		if (!found && missing && must_exist)
			make_fatal("No rule to make target '%s'", name);
		if (!found)
			return 0;
	}

	/* A double-colon makefile rule without prerequisites would run every time: GNU make skips it. */
	if (target->is_double_colon && target->double_colon != NULL && target->double_colon->dependencies == NULL)
		return 0;

	/* Its time before, the update, and its time after. */
	update_time_of(target);
	existed = target->exists;
	seconds = target->seconds;
	nanoseconds = target->nanoseconds;
	memset(&goal, 0, sizeof(goal));
	goal.target = target;
	failed = update_goals(&goal, 1, 0);
	if (failed)
		exit(2);
	update_time_of(target);

	/* Succeeded: whether the file changed. */
	if (target->exists != existed || target->seconds != seconds || target->nanoseconds != nanoseconds)
		return 1;
	return 0;
}

/*
 * Starts make again with the same arguments, from the directory it was
 * started in, counting the restarts in MAKE_RESTARTS so that a makefile
 * that always changes does not loop.
 */
static void
restart(
	char **argv,
	const char *make_path,
	const char *start_directory)
{
	const char *restarts;
	const char *slash;
	char number[32];
	int count;

	/* A bounded number of restarts. */
	restarts = getenv("MAKE_RESTARTS");
	count = 0;
	if (restarts != NULL)
		count = atoi(restarts);
	if (count >= 10) {
		make_message("warning: makefiles keep changing; not restarting again");
		return;
	}

	/* The count goes to the next start. */
	snprintf(number, sizeof(number), "%d", count + 1);
	setenv("MAKE_RESTARTS", number, 1);

	/* The same program with the same arguments, where it started. */
	fflush(stdout);
	if (start_directory[0] != '\0')
		(void)chdir(start_directory);
	slash = strchr(make_path, '/');
	if (slash != NULL) {
		execv(make_path, argv);
	} else {
		execvp(make_path, argv);
	}

	/* exec returned: the program could not be started. */
	make_fatal("%s: %s", make_path, strerror(errno));
}

/* Says which directory make works in: "make[1]: Entering directory '...'". */
static void
directory_message(
	const char *verb)
{
	char directory[4096];
	char *found;

	/* The directory now. */
	found = getcwd(directory, sizeof(directory));
	if (found == NULL)
		return;

	/* Succeeded: on standard output, as GNU make writes it. */
	printf("%s: %s directory '%s'\n", make_program(), verb, directory);
	fflush(stdout);
}

/*
 * Makes the goals: those of the command line, or .DEFAULT_GOAL, or the
 * first target.  Returns 1 when any could not be made.
 */
static int
make_goals(
	const struct request *request)
{
	struct goal *goals;
	struct goal single;
	struct target *target;
	const char *name;
	const char *cursor;
	const char *word;
	char *value;
	size_t length;
	size_t index;
	size_t read;
	int failed;
	int different;

	/* The command line's goals, in order, made together. */
	if (request->goal_count > 0) {
		/* One entry for each goal. */
		goals = make_malloc(request->goal_count * sizeof(*goals));
		memset(goals, 0, request->goal_count * sizeof(*goals));

		/* The file of a goal stays, also when a chain of implicit rules for another goal makes it. */
		for (index = 0; index < request->goal_count; index++) {
			target = target_enter(request->goals[index]);
			target->kept = 1;
			goals[index].target = target;
		}

		/* Makes them, at the same time as far as jobs are free. */
		failed = update_goals(goals, request->goal_count, 1);
		free(goals);

		/* Reports whether any goal failed. */
		return failed;
	}

	/* The first target, unless .DEFAULT_GOAL has another name now. */
	name = rule_default_goal();
	value = value_now(".DEFAULT_GOAL");
	different = 0;
	if (value != NULL)
		different = 1;
	if (value != NULL && name != NULL)
		different = strcmp(value, name);

	/* A value that a makefile wrote is one word; without any it leaves the first target. */
	if (different != 0) {
		cursor = value;
		word = make_next_word(&cursor, &length);
		if (word != NULL) {
			name = make_strndup(word, length);
			word = make_next_word(&cursor, &length);
			if (word != NULL)
				make_fatal(".DEFAULT_GOAL contains more than one target");
		}
	}

	/* Without a name there is nothing to make. */
	free(value);
	if (name == NULL) {
		read = read_makefile_count();
		if (read == 0)
			make_fatal("No targets specified and no makefile found");
		make_fatal("No targets");
	}

	/* Succeeded or not: the one goal. */
	memset(&single, 0, sizeof(single));
	single.target = target_enter(name);
	failed = update_goals(&single, 1, 1);
	return failed;
}
