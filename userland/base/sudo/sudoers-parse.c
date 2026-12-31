/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The grammar of /etc/sudoers, a part of the one the sudoers(5) of other
 * systems describes:
 *
 *   line      = [ defaults | rule ] [ "#" comment ]
 *   defaults  = "Defaults" setting { "," setting }
 *   setting   = "timestamp_timeout" "=" minutes | "!timestamp_timeout"
 *             | "secure_path" "=" string | "env_reset"
 *             | { "!" } "tty_tickets" | { "!" } "authenticate"
 *   rule      = userlist "ALL" "=" spec { "," spec }
 *   userlist  = user { "," user }
 *   user      = { "!" } ( "ALL" | name | "%" name )
 *   spec      = [ runas ] { tag } { "!" } command
 *   runas     = "(" [ userlist ] [ ":" grouplist ] ")"
 *   tag       = "NOPASSWD:" | "PASSWD:"
 *   command   = "ALL" | path [ '""' | word { word } ]
 *
 * A backslash at the end of a line joins the next one to it.  What this sudo
 * does not do (include files, host names, aliases, environment lists, numeric
 * IDs, wildcards, other tags) is an error naming its line, never passed over:
 * an administrator takes a limit written in the file to hold.  Any error makes
 * the whole file give nothing.
 */

#include "userland/base/sudo/sudoers.h"

#include <errno.h>
#include <string.h>

/* The longest name a reason repeats; a longer one is not shown in part. */
#define PARSE_NAME_SHOWN	64U

/* The nanoseconds of a minute. */
#define PARSE_MINUTE		((uint64_t)60U * 1000000000U)

/* The most whole minutes whose nanoseconds fit in 64 bits. */
#define PARSE_MINUTES_MOST	(UINT64_MAX / PARSE_MINUTE)

/* The bytes that end a name, and those a backslash may stand before in one. */
#define PARSE_NAME_STOP		"!=:,()"
#define PARSE_NAME_ESCAPES	"!=:,()\\ \t#"

/* The same for a command's path and arguments. */
#define PARSE_WORD_STOP		",:="
#define PARSE_WORD_ESCAPES	",:=\\ \t#"

/* The bytes a value of Defaults stops at; ":" is part of it, as in secure_path=/sbin:/bin. */
#define PARSE_VALUE_STOP	",="

/* One parse: the rules it fills, where it reports, and the logical line it reads. */
struct parser {
	struct sudoers *rules;
	struct sudoers_error *error;
	const char *cursor;
	unsigned long line;	/* where the logical line starts in the file */
};

/*
 * The logical line being read, its continuations joined and its comment off.
 * It is static because of its size; sudo has one thread, and it is used only
 * while sudoers_parse runs.
 */
static char parse_line_text[SUDOERS_FILE_MAX + 1U];

static int parse_fail(struct parser *parser, const char *reason);
static int parse_fail_name(struct parser *parser, const char *format, const char *name, size_t length);
static int parse_logical(struct parser *parser, const char *text, size_t length, size_t *position, unsigned long *physical);
static size_t parse_comment(const char *bytes, size_t size, int quoting, int *quoted);
static int parse_comment_check(struct parser *parser, const char *before, size_t before_length, const char *piece, size_t comment, size_t size);
static int parse_blank_only(const char *bytes, size_t length);
static int parse_line(struct parser *parser);
static int parse_rule(struct parser *parser);
static int parse_host(struct parser *parser);
static int parse_specs(struct parser *parser, const struct sudoers_range *users);
static int parse_list(struct parser *parser, int group_list, struct sudoers_range *range);
static int parse_runas(struct parser *parser, struct sudoers_spec *spec);
static int parse_tags(struct parser *parser, struct sudoers_spec *spec);
static int parse_command(struct parser *parser, struct sudoers_spec *spec);
static int parse_command_check(struct parser *parser, const char *word);
static int parse_arguments(struct parser *parser, struct sudoers_spec *spec);
static int parse_colon(struct parser *parser);
static int parse_defaults(struct parser *parser);
static int parse_setting(struct parser *parser);
static int parse_value(struct parser *parser, const char *name, size_t length, size_t *offset);
static int parse_timeout(struct parser *parser, size_t offset);
static int parse_secure_path(struct parser *parser, size_t offset);
static int parse_word(struct parser *parser, const char *stop, const char *escapable, size_t *offset);
static int parse_text_add(struct parser *parser, char byte);
static int parse_item_add(struct parser *parser, int kind, int negated, size_t name);
static int parse_negations(struct parser *parser);
static void parse_blanks(struct parser *parser);
static size_t parse_keyword(const char *text);
static int parse_keyword_is(const char *text, size_t length, const char *word);
static int parse_wild(const char *word);

/*
 * Reads the text of a file of rules.  The file's name goes into error, which
 * also takes the line and the reason of the first trouble.
 */
int
sudoers_parse(
	const char *text,
	size_t length,
	const char *name,
	struct sudoers *rules,
	struct sudoers_error *error)
{
	struct sudoers_spec *spec;
	struct parser parser;
	unsigned long physical;
	size_t position;
	size_t index;
	int failed;

	/* Nothing is wrong yet. */
	error->name = name;
	error->line = 0;
	error->reason[0] = '\0';

	/* Empty rules, with the settings a file without Defaults has. */
	rules->spec_count = 0;
	rules->item_count = 0;
	rules->word_count = 0;
	rules->text_used = 0;
	rules->timeout = SUDOERS_TIMEOUT_DEFAULT;
	rules->tty_tickets = 1;
	rules->authenticate = 1;
	rules->secure_path_set = 0;
	rules->secure_path = 0;
	parser.rules = rules;
	parser.error = error;

	/* Each logical line. */
	position = 0;
	physical = 1;
	while (position < length) {
		failed = parse_logical(&parser, text, length, &position, &physical);
		if (failed != 0)
			return EINVAL;

		/* Reads what the line says. */
		parser.cursor = parse_line_text;
		failed = parse_line(&parser);
		if (failed != 0)
			return EINVAL;
	}

	/* A command without a tag goes by the authenticate setting, wherever in the file that stands. */
	for (index = 0; index < rules->spec_count; index++) {
		spec = &rules->specs[index];
		if (!spec->tag_written)
			spec->no_password = !rules->authenticate;
	}

	/* Succeeded: the whole file is read. */
	return 0;
}

/* Records why the line is wrong.  Returns -1. */
static int
parse_fail(
	struct parser *parser,
	const char *reason)
{
	/* The line and the reason. */
	parser->error->line = parser->line;
	(void)snprintf(parser->error->reason, sizeof(parser->error->reason), "%s", reason);

	/* Succeeded in recording a failure. */
	return -1;
}

/* Records a reason whose %s is a name from the file.  Returns -1. */
static int
parse_fail_name(
	struct parser *parser,
	const char *format,
	const char *name,
	size_t length)
{
	char shown[PARSE_NAME_SHOWN + 1U];

	/* A name too long is not shown in part. */
	if (length > PARSE_NAME_SHOWN) {
		(void)snprintf(shown, sizeof(shown), "(a name too long to show)");
	} else {
		memcpy(shown, name, length);
		shown[length] = '\0';
	}

	/* The line and the reason. */
	parser->error->line = parser->line;
	(void)snprintf(parser->error->reason, sizeof(parser->error->reason), format, shown);

	/* Succeeded in recording a failure. */
	return -1;
}

/*
 * Joins the next logical line into parse_line_text, without its comment.  A
 * comment never continues, so that it cannot swallow the line below it.
 */
static int
parse_logical(
	struct parser *parser,
	const char *text,
	size_t length,
	size_t *position,
	unsigned long *physical)
{
	const char *start;
	const char *newline;
	const char *found;
	size_t used;
	size_t size;
	size_t comment;
	size_t piece;
	size_t slashes;
	size_t blank;
	int defaults;
	int quoted;
	int continued;
	int differs;
	int failed;

	/* The line it starts on is the one any trouble of it names. */
	parser->line = *physical;
	used = 0;
	quoted = 0;
	defaults = 0;

	/* Each physical line of it. */
	do {
		start = text + *position;
		newline = memchr(start, '\n', length - *position);
		size = length - *position;
		if (newline != NULL)
			size = (size_t)(newline - start);

		/* Bytes a line of this file never holds. */
		found = memchr(start, '\0', size);
		if (found != NULL) {
			failed = parse_fail(parser, "the file holds a NUL byte");
			return failed;
		}

		/* Nor a carriage return. */
		found = memchr(start, '\r', size);
		if (found != NULL) {
			failed = parse_fail(parser, "expected a line without a carriage return");
			return failed;
		}

		/* A quoted string is read only in a Defaults line, where "#" in it is not a comment. */
		if (used == 0U) {
			for (blank = 0; blank < size; blank++) {
				if (start[blank] != ' ' && start[blank] != '\t')
					break;
			}

			/* Only the word Defaults, written whole, counts. */
			defaults = 0;
			differs = 1;
			if (size - blank >= 8U)
				differs = memcmp(start + blank, "Defaults", 8U);

			/* The line is a Defaults line. */
			if (differs == 0)
				defaults = 1;
		}

		/* The comment, or a backslash that continues the line. */
		comment = parse_comment(start, size, defaults, &quoted);
		continued = 0;
		piece = comment;
		if (comment < size) {
			failed = parse_comment_check(parser, parse_line_text, used, start, comment, size);
			if (failed != 0)
				return -1;
		} else {
			for (slashes = 0; slashes < size; slashes++) {
				if (start[size - slashes - 1U] != '\\')
					break;
			}

			/* An odd number of backslashes at the end continues the line. */
			if (slashes % 2U != 0U) {
				piece = size - 1U;
				continued = 1;
			}
		}

		/* The piece joins the line. */
		if (piece > SUDOERS_FILE_MAX - used) {
			failed = parse_fail(parser, "the line is too long");
			return failed;
		}

		/* It is added to what was read of the line. */
		memcpy(parse_line_text + used, start, piece);
		used += piece;

		/* Past the line and its end. */
		*position += size;
		if (newline != NULL) {
			*position += 1U;
			*physical += 1U;
		}
	} while (continued && *position < length);

	/* Succeeded: the line is read. */
	parse_line_text[used] = '\0';
	return 0;
}

/* Finds where a comment begins in a physical line: at an unquoted, unescaped "#".  Returns size without one. */
static size_t
parse_comment(
	const char *bytes,
	size_t size,
	int quoting,
	int *quoted)
{
	size_t index;

	/* Each byte, keeping track of quoted strings when the line has them. */
	for (index = 0; index < size; index++) {
		if (*quoted) {
			if (bytes[index] == '"')
				*quoted = 0;

			/* Nothing inside a string is a comment. */
			continue;
		}

		/* A backslash takes the next byte with it. */
		if (bytes[index] == '\\') {
			index++;
			continue;
		}

		/* A quote opens a string. */
		if (bytes[index] == '"' && quoting) {
			*quoted = 1;
			continue;
		}

		/* The comment begins here. */
		if (bytes[index] == '#')
			return index;
	}

	/* No comment. */
	return size;
}

/* Refuses the "#" lines that other systems read as something else, so that they are not taken for comments. */
static int
parse_comment_check(
	struct parser *parser,
	const char *before,
	size_t before_length,
	const char *piece,
	size_t comment,
	size_t size)
{
	const char *word;
	size_t length;
	int blank;
	int first;
	int include;
	int directory;
	int failed;

	/* "#include" and "#includedir" as the first word of the line. */
	word = piece + comment + 1U;
	blank = parse_blank_only(before, before_length);
	first = parse_blank_only(piece, comment);
	if (blank && first) {
		/* The word after the "#". */
		for (length = 0; comment + 1U + length < size; length++) {
			if (word[length] == ' ' || word[length] == '\t')
				break;
		}

		/* Either of the two directives is refused. */
		include = parse_keyword_is(word, length, "include");
		directory = parse_keyword_is(word, length, "includedir");
		if (include || directory) {
			failed = parse_fail(parser, "include files are not supported");
			return failed;
		}
	}

	/* "#1000" is a user ID elsewhere. */
	if (comment + 1U < size && word[0] >= '0' && word[0] <= '9') {
		failed = parse_fail(parser, "numeric IDs are not supported; put a space after # for a comment");
		return failed;
	}

	/* Succeeded: it is a comment. */
	return 0;
}

/* Tells whether length bytes are all spaces and tabs. */
static int
parse_blank_only(
	const char *bytes,
	size_t length)
{
	size_t index;

	/* Each byte. */
	for (index = 0; index < length; index++) {
		if (bytes[index] != ' ' && bytes[index] != '\t')
			return 0;
	}

	/* Succeeded: nothing but blanks. */
	return 1;
}

/* Reads one logical line: an include, a Defaults line, an alias or a rule. */
static int
parse_line(
	struct parser *parser)
{
	static const char *const aliases[] = { "User_Alias", "Runas_Alias", "Host_Alias", "Cmnd_Alias", "Cmd_Alias" };
	size_t length;
	size_t index;
	char next;
	int matches;
	int include;
	int directory;
	int failed;

	/* An empty line says nothing. */
	parse_blanks(parser);
	if (*parser->cursor == '\0')
		return 0;

	/* The include directives of other systems. */
	if (*parser->cursor == '@') {
		length = parse_keyword(parser->cursor + 1);
		include = parse_keyword_is(parser->cursor + 1, length, "include");
		directory = parse_keyword_is(parser->cursor + 1, length, "includedir");
		if (include || directory) {
			failed = parse_fail(parser, "include files are not supported");
			return failed;
		}
	}

	/* Settings, for everyone only. */
	length = parse_keyword(parser->cursor);
	matches = parse_keyword_is(parser->cursor, length, "Defaults");
	if (matches) {
		next = parser->cursor[length];
		if (next == ':' || next == '@' || next == '>' || next == '!') {
			failed = parse_fail(parser, "Defaults for a user, host or command are not supported");
			return failed;
		}

		/* Defaults alone: the settings follow. */
		if (next == ' ' || next == '\t' || next == '\0') {
			parser->cursor += length;
			failed = parse_defaults(parser);
			if (failed != 0)
				return failed;

			/* Succeeded: the settings are taken. */
			return 0;
		}
	}

	/* The alias definitions of other systems. */
	for (index = 0; index < sizeof(aliases) / sizeof(aliases[0]); index++) {
		matches = parse_keyword_is(parser->cursor, length, aliases[index]);
		if (matches) {
			failed = parse_fail(parser, "aliases are not supported");
			return failed;
		}
	}

	/* Anything else is a rule. */
	failed = parse_rule(parser);
	if (failed != 0)
		return failed;

	/* Succeeded: the rule is read. */
	return 0;
}

/* Reads "userlist ALL = spec, ...". */
static int
parse_rule(
	struct parser *parser)
{
	struct sudoers_range users;
	int failed;

	/* Who the rule is for. */
	failed = parse_list(parser, 0, &users);
	if (failed != 0)
		return -1;

	/* On which host: only ALL. */
	failed = parse_host(parser);
	if (failed != 0)
		return -1;

	/* What they may run. */
	failed = parse_specs(parser, &users);
	if (failed != 0)
		return failed;

	/* Succeeded: the rule is read. */
	return 0;
}

/* Reads "ALL =", the only host this sudo knows. */
static int
parse_host(
	struct parser *parser)
{
	static const char *const host_message = "the host must be ALL; host names are not supported";
	const char *word;
	size_t length;
	int all;
	int failed;

	/* A host must be there. */
	if (*parser->cursor == '!') {
		failed = parse_fail(parser, host_message);
		return failed;
	}

	/* Nothing before the sign. */
	if (*parser->cursor == '=' || *parser->cursor == '\0') {
		failed = parse_fail(parser, "expected a host (ALL) before '='");
		return failed;
	}

	/* The word up to a blank or a delimiter. */
	word = parser->cursor;
	for (length = 0; word[length] != '\0'; length++) {
		if (word[length] == ' ' || word[length] == '\t' || word[length] == '=' || word[length] == ',' || word[length] == ':')
			break;
	}

	/* Only ALL names a host. */
	all = parse_keyword_is(word, length, "ALL");
	if (!all) {
		failed = parse_fail(parser, host_message);
		return failed;
	}

	/* Past the host. */
	parser->cursor += length;

	/* A list of hosts is refused the same way. */
	parse_blanks(parser);
	if (*parser->cursor == ',') {
		failed = parse_fail(parser, host_message);
		return failed;
	}

	/* The specs follow the sign. */
	if (*parser->cursor != '=') {
		failed = parse_fail(parser, "expected '=' after the host ALL");
		return failed;
	}

	/* Past the sign. */
	parser->cursor++;

	/* Succeeded: the host is ALL. */
	return 0;
}

/* Reads the specs after "=": the run-as list and the tags hold until they are changed. */
static int
parse_specs(
	struct parser *parser,
	const struct sudoers_range *users)
{
	struct sudoers *rules;
	struct sudoers_spec current;
	struct sudoers_spec *spec;
	int failed;

	/* The first spec has no list and no tag. */
	rules = parser->rules;
	memset(&current, 0, sizeof(current));
	current.users = *users;

	/* Each spec between the commas. */
	for (;;) {
		parse_blanks(parser);
		if (*parser->cursor == '(') {
			failed = parse_runas(parser, &current);
			if (failed != 0)
				return -1;
		}

		/* The tags before the command. */
		failed = parse_tags(parser, &current);
		if (failed != 0)
			return -1;

		/* Room for it. */
		if (rules->spec_count == SUDOERS_SPECS_MAX) {
			failed = parse_fail(parser, "the file has too many commands");
			return failed;
		}

		/* The spec starts from what the line holds so far. */
		spec = &rules->specs[rules->spec_count];
		*spec = current;
		failed = parse_command(parser, spec);
		if (failed != 0)
			return -1;

		/* The spec is kept. */
		rules->spec_count++;

		/* The next one, or the end of the line. */
		parse_blanks(parser);
		if (*parser->cursor == ',') {
			parser->cursor++;
			continue;
		}

		/* The end of the line ends the rule. */
		if (*parser->cursor == '\0')
			break;

		/* A colon starts what follows the last command. */
		if (*parser->cursor == ':') {
			failed = parse_colon(parser);
			return failed;
		}

		/* Anything else does not belong here. */
		failed = parse_fail(parser, "expected ',' or the end of the line");
		return failed;
	}

	/* Succeeded: the rule is read. */
	return 0;
}

/* Reads a list of names between commas: users, run-as users (group_list 0) or run-as groups. */
static int
parse_list(
	struct parser *parser,
	int group_list,
	struct sudoers_range *range)
{
	const char *name;
	size_t offset;
	size_t length;
	int negated;
	int kind;
	int matches;
	int failed;

	/* The names are added one after the other. */
	range->first = parser->rules->item_count;
	for (;;) {
		parse_blanks(parser);
		negated = parse_negations(parser);

		/* "%name" is a group among users. */
		kind = SUDOERS_ITEM_NAME;
		if (*parser->cursor == '%') {
			if (group_list) {
				failed = parse_fail(parser, "expected a group name without %");
				return failed;
			}

			/* Past the %, which makes the name a group. */
			parser->cursor++;
			kind = SUDOERS_ITEM_GROUP;
		}

		/* The name itself. */
		failed = parse_word(parser, PARSE_NAME_STOP, PARSE_NAME_ESCAPES, &offset);
		if (failed != 0)
			return -1;

		/* It must not be empty. */
		name = parser->rules->text + offset;
		length = strlen(name);
		if (length == 0U) {
			if (group_list) {
				failed = parse_fail(parser, "expected a group name");
				return failed;
			}

			/* Else a user was expected. */
			failed = parse_fail(parser, "expected a user name");
			return failed;
		}

		/* A netgroup. */
		if (name[0] == '+') {
			failed = parse_fail_name(parser, "%s is not supported", name, length);
			return failed;
		}

		/* ALL among users stands for everyone. */
		matches = strcmp(name, "ALL");
		if (kind == SUDOERS_ITEM_NAME && matches == 0)
			kind = SUDOERS_ITEM_ALL;

		/* The name joins the list. */
		failed = parse_item_add(parser, kind, negated, offset);
		if (failed != 0)
			return -1;

		/* Another name after a comma. */
		parse_blanks(parser);
		if (*parser->cursor != ',')
			break;

		/* Past the comma. */
		parser->cursor++;
	}

	/* Succeeded: the list is read. */
	range->count = parser->rules->item_count - range->first;
	return 0;
}

/* Reads "( [users] [ : groups ] )". */
static int
parse_runas(
	struct parser *parser,
	struct sudoers_spec *spec)
{
	int failed;

	/* Past the parenthesis, with no lists yet. */
	parser->cursor++;
	spec->runas_written = 1;
	spec->runas_users.first = 0;
	spec->runas_users.count = 0;
	spec->runas_groups.first = 0;
	spec->runas_groups.count = 0;

	/* The users. */
	parse_blanks(parser);
	if (*parser->cursor != ':' && *parser->cursor != ')') {
		failed = parse_list(parser, 0, &spec->runas_users);
		if (failed != 0)
			return -1;
	}

	/* The groups after a colon. */
	parse_blanks(parser);
	if (*parser->cursor == ':') {
		parser->cursor++;
		parse_blanks(parser);
		if (*parser->cursor != ')') {
			failed = parse_list(parser, 1, &spec->runas_groups);
			if (failed != 0)
				return -1;
		}
	}

	/* The end of the lists. */
	parse_blanks(parser);
	if (*parser->cursor != ')') {
		failed = parse_fail(parser, "expected ')' after the run-as list");
		return failed;
	}

	/* Past the parenthesis. */
	parser->cursor++;

	/* Succeeded: the list is read. */
	return 0;
}

/* Reads the tags before a command: NOPASSWD: and PASSWD:. */
static int
parse_tags(
	struct parser *parser,
	struct sudoers_spec *spec)
{
	static const char *const digests[] = { "sha224", "sha256", "sha384", "sha512" };
	const char *word;
	const char *after;
	size_t length;
	size_t index;
	int matches;
	int failed;

	/* Each word followed by a colon. */
	for (;;) {
		parse_blanks(parser);
		word = parser->cursor;
		length = parse_keyword(word);
		if (length == 0U)
			break;

		/* Blanks may stand before the colon. */
		after = word + length;
		while (*after == ' ' || *after == '\t')
			after++;

		/* Only a word with a colon is a tag. */
		if (*after != ':')
			break;

		/* "ALL" before a colon is a command, followed by a second host part. */
		matches = parse_keyword_is(word, length, "ALL");
		if (matches)
			break;

		/* NOPASSWD: and PASSWD: are the tags taken. */
		matches = parse_keyword_is(word, length, "NOPASSWD");
		if (matches) {
			spec->tag_written = 1;
			spec->no_password = 1;
		} else {
			matches = parse_keyword_is(word, length, "PASSWD");
			if (matches) {
				spec->tag_written = 1;
				spec->no_password = 0;
			} else {
				/* A digest of the command, or a tag of other systems. */
				for (index = 0; index < sizeof(digests) / sizeof(digests[0]); index++) {
					matches = parse_keyword_is(word, length, digests[index]);
					if (matches) {
						failed = parse_fail_name(parser, "%s is not supported", word, length);
						return failed;
					}
				}

				/* Any other tag. */
				failed = parse_fail_name(parser, "the tag %s is not supported", word, length);
				return failed;
			}
		}

		/* Past the colon. */
		parser->cursor = after + 1;
	}

	/* Succeeded: the tags are read. */
	return 0;
}

/* Reads "{!} ALL" or "{!} /path [arguments]". */
static int
parse_command(
	struct parser *parser,
	struct sudoers_spec *spec)
{
	const char *word;
	size_t offset;
	int negated;
	int matches;
	int failed;

	/* An odd number of "!" refuses. */
	negated = parse_negations(parser);
	spec->negated = negated;
	failed = parse_word(parser, PARSE_WORD_STOP, PARSE_WORD_ESCAPES, &offset);
	if (failed != 0)
		return -1;

	/* ALL, or a path. */
	word = parser->rules->text + offset;

	/* ALL takes no arguments. */
	matches = strcmp(word, "ALL");
	if (matches == 0) {
		spec->all = 1;
		spec->arguments = SUDOERS_ARGUMENTS_ANY;
		parse_blanks(parser);
		if (*parser->cursor != '\0' && *parser->cursor != ',' && *parser->cursor != ':') {
			failed = parse_fail(parser, "expected ',' or the end of the line after ALL");
			return failed;
		}

		/* Succeeded: the command is ALL. */
		return 0;
	}

	/* Anything else is a path, which may be followed by arguments. */
	failed = parse_command_check(parser, word);
	if (failed != 0)
		return -1;

	/* The command is that file. */
	spec->all = 0;
	spec->path = offset;
	failed = parse_arguments(parser, spec);
	if (failed != 0)
		return failed;

	/* Succeeded: the command and its arguments are read. */
	return 0;
}

/* Refuses a command that is not an absolute path to one file. */
static int
parse_command_check(
	struct parser *parser,
	const char *word)
{
	size_t length;
	int edit;
	int list;
	int wild;
	int failed;

	/* Nothing at all. */
	length = strlen(word);
	if (length == 0U) {
		failed = parse_fail(parser, "expected a command: ALL or an absolute path");
		return failed;
	}

	/* The pseudo commands and netgroups of other systems. */
	edit = strcmp(word, "sudoedit");
	list = strcmp(word, "list");
	if (edit == 0 || list == 0 || word[0] == '+') {
		failed = parse_fail_name(parser, "%s is not supported", word, length);
		return failed;
	}

	/* A pattern. */
	wild = parse_wild(word);
	if (wild) {
		failed = parse_fail(parser, "wildcards and regular expressions are not supported");
		return failed;
	}

	/* Only a file, by its absolute path. */
	if (word[0] != '/') {
		failed = parse_fail(parser, "expected a command: ALL or an absolute path");
		return failed;
	}

	/* A directory would be every file in it. */
	if (word[length - 1U] == '/') {
		failed = parse_fail(parser, "a directory is not supported as a command");
		return failed;
	}

	/* Succeeded: the command is one file. */
	return 0;
}

/* Reads the arguments of a command: none (any), "" (none) or words. */
static int
parse_arguments(
	struct parser *parser,
	struct sudoers_spec *spec)
{
	struct sudoers *rules;
	const char *word;
	size_t offset;
	int matches;
	int wild;
	int failed;

	/* Any arguments, until some are written. */
	rules = parser->rules;
	spec->arguments = SUDOERS_ARGUMENTS_ANY;
	spec->words.first = rules->word_count;

	/* Each word until the next spec or host part. */
	for (;;) {
		parse_blanks(parser);
		if (*parser->cursor == '\0' || *parser->cursor == ',' || *parser->cursor == ':')
			break;

		/* A bare sign is refused. */
		if (*parser->cursor == '=') {
			failed = parse_fail(parser, "expected \\= for '=' in a command");
			return failed;
		}

		/* The next word. */
		failed = parse_word(parser, PARSE_WORD_STOP, PARSE_WORD_ESCAPES, &offset);
		if (failed != 0)
			return -1;

		/* No pattern may stand as an argument. */
		word = rules->text + offset;
		wild = parse_wild(word);
		if (wild) {
			failed = parse_fail(parser, "wildcards and regular expressions are not supported");
			return failed;
		}

		/* "" alone means no arguments. */
		matches = strcmp(word, "\"\"");
		if (matches == 0) {
			if (spec->arguments != SUDOERS_ARGUMENTS_ANY) {
				failed = parse_fail(parser, "expected \"\" alone");
				return failed;
			}

			/* The arguments are none. */
			spec->arguments = SUDOERS_ARGUMENTS_NONE;
			continue;
		}

		/* Nothing may follow "". */
		if (spec->arguments == SUDOERS_ARGUMENTS_NONE) {
			failed = parse_fail(parser, "expected nothing after \"\"");
			return failed;
		}

		/* One more word. */
		if (rules->word_count == SUDOERS_WORDS_MAX) {
			failed = parse_fail(parser, "the file is too large for sudo");
			return failed;
		}

		/* The word is kept. */
		rules->words[rules->word_count] = offset;
		rules->word_count++;
		spec->arguments = SUDOERS_ARGUMENTS_LIST;
	}

	/* Succeeded: the arguments are read. */
	spec->words.count = rules->word_count - spec->words.first;
	return 0;
}

/* Says what a colon after a command is: a second host part, or one that needed a backslash.  Returns -1. */
static int
parse_colon(
	struct parser *parser)
{
	const char *cursor;
	int failed;

	/* A second host part has "=" after it. */
	for (cursor = parser->cursor + 1; *cursor != '\0'; cursor++) {
		if (*cursor == '\\' && cursor[1] != '\0') {
			cursor++;
			continue;
		}

		/* An "=" after it makes it a host part. */
		if (*cursor == '=') {
			failed = parse_fail(parser, "only one host part is supported");
			return failed;
		}
	}

	/* A colon in a command. */
	failed = parse_fail(parser, "expected \\: for ':' in a command");
	return failed;
}

/* Reads the settings of a Defaults line, between commas. */
static int
parse_defaults(
	struct parser *parser)
{
	int failed;

	/* Each setting. */
	for (;;) {
		failed = parse_setting(parser);
		if (failed != 0)
			return -1;

		/* A comma leads to the next one. */
		parse_blanks(parser);
		if (*parser->cursor == '\0')
			break;

		/* Nothing else may follow a setting. */
		if (*parser->cursor != ',') {
			failed = parse_fail(parser, "expected ',' or the end of the line");
			return failed;
		}

		/* Past the comma. */
		parser->cursor++;
	}

	/* Succeeded: the line is read. */
	return 0;
}

/* Reads one setting.  A later value of a setting replaces an earlier one. */
static int
parse_setting(
	struct parser *parser)
{
	static const char *const lists[] = { "env_keep", "env_check", "env_delete" };
	const char *name;
	size_t length;
	size_t index;
	size_t offset;
	int negated;
	int matches;
	int reset;
	int tickets;
	int authenticate;
	int timeout;
	int path;
	int failed;

	/* The setting's name; an odd number of "!" before it turns it off. */
	parse_blanks(parser);
	negated = 0;
	while (*parser->cursor == '!') {
		negated = !negated;
		parser->cursor++;
		parse_blanks(parser);
	}

	/* The name follows. */
	name = parser->cursor;
	length = parse_keyword(name);
	if (length == 0U) {
		failed = parse_fail(parser, "expected a Defaults setting");
		return failed;
	}

	/* Past the name and the blanks after it. */
	parser->cursor += length;
	parse_blanks(parser);

	/* The switches: env_reset always holds, the other two are turned with "!". */
	reset = parse_keyword_is(name, length, "env_reset");
	if (reset && negated) {
		failed = parse_fail_name(parser, "!%s is not supported", name, length);
		return failed;
	}

	/* The other two switches. */
	tickets = parse_keyword_is(name, length, "tty_tickets");
	authenticate = parse_keyword_is(name, length, "authenticate");
	if (reset || tickets || authenticate) {
		if (*parser->cursor == '=') {
			failed = parse_fail_name(parser, "expected no value for %s", name, length);
			return failed;
		}

		/* The switch takes its new state. */
		if (tickets)
			parser->rules->tty_tickets = !negated;

		/* Or the other one. */
		if (authenticate)
			parser->rules->authenticate = !negated;

		/* Succeeded: the switch is turned. */
		return 0;
	}

	/* "!timestamp_timeout" is a time of 0: every run asks. */
	timeout = parse_keyword_is(name, length, "timestamp_timeout");
	path = parse_keyword_is(name, length, "secure_path");
	if (timeout && negated) {
		if (*parser->cursor == '=') {
			failed = parse_fail_name(parser, "expected no value for !%s", name, length);
			return failed;
		}

		/* Every run asks. */
		parser->rules->timeout = 0;
		return 0;
	}

	/* The two with a value. */
	if (timeout || path) {
		if (negated) {
			failed = parse_fail_name(parser, "!%s is not supported", name, length);
			return failed;
		}

		/* The value after the sign. */
		failed = parse_value(parser, name, length, &offset);
		if (failed != 0)
			return -1;

		/* Each of the two reads its own value. */
		if (timeout)
			failed = parse_timeout(parser, offset);
		else
			failed = parse_secure_path(parser, offset);

		/* A value the reader refused. */
		if (failed != 0)
			return failed;

		/* Succeeded: the setting holds. */
		return 0;
	}

	/* The environment lists of other systems. */
	for (index = 0; index < sizeof(lists) / sizeof(lists[0]); index++) {
		matches = parse_keyword_is(name, length, lists[index]);
		if (matches) {
			failed = parse_fail_name(parser, "%s is not supported", name, length);
			return failed;
		}
	}

	/* A setting this sudo does not have. */
	failed = parse_fail_name(parser, "the Defaults setting %s is not supported", name, length);
	return failed;
}

/* Reads "= value" or '= "value"' after a setting's name into the text. */
static int
parse_value(
	struct parser *parser,
	const char *name,
	size_t length,
	size_t *offset)
{
	int failed;

	/* The equals sign. */
	if (*parser->cursor != '=') {
		failed = parse_fail_name(parser, "expected '=' after %s", name, length);
		return failed;
	}

	/* Past the sign. */
	parser->cursor++;
	parse_blanks(parser);

	/* A word, or a string in quotes with every byte as it is. */
	if (*parser->cursor != '"') {
		failed = parse_word(parser, PARSE_VALUE_STOP, PARSE_WORD_ESCAPES, offset);
		if (failed != 0)
			return -1;

		/* A value with "=" in it needs quotes. */
		if (*parser->cursor == '=') {
			failed = parse_fail_name(parser, "expected quotes around the value of %s", name, length);
			return failed;
		}

		/* Succeeded: the word is the value. */
		return 0;
	}

	/* Past the opening quote. */
	parser->cursor++;
	*offset = parser->rules->text_used;
	while (*parser->cursor != '"') {
		if (*parser->cursor == '\0') {
			failed = parse_fail(parser, "expected '\"' at the end of the string");
			return failed;
		}

		/* Each byte as it is. */
		failed = parse_text_add(parser, *parser->cursor);
		if (failed != 0)
			return -1;

		/* Past it. */
		parser->cursor++;
	}

	/* Past the closing quote. */
	parser->cursor++;
	failed = parse_text_add(parser, '\0');
	if (failed != 0)
		return failed;

	/* Succeeded: the quoted value is kept. */
	return 0;
}

/*
 * Takes timestamp_timeout: minutes with a decimal part or not, the digits past
 * a nanosecond dropped.  0 (-0 too) asks every time; below zero, or past 64
 * bits of nanoseconds, the memory lasts until the next boot.
 */
static int
parse_timeout(
	struct parser *parser,
	size_t offset)
{
	static const char *const message = "expected a number of minutes for timestamp_timeout";
	const char *cursor;
	uint64_t whole;
	uint64_t fraction;
	uint64_t scale;
	uint64_t digit;
	int negative;
	int digits;
	int nonzero;
	int forever;
	int failed;

	/* The sign. */
	cursor = parser->rules->text + offset;
	negative = 0;
	if (*cursor == '-') {
		negative = 1;
		cursor++;
	}

	/* The whole minutes; past the most that fit, only that it is so counts. */
	whole = 0;
	digits = 0;
	nonzero = 0;
	forever = 0;
	for (; *cursor >= '0' && *cursor <= '9'; cursor++) {
		digit = (uint64_t)(*cursor - '0');
		digits = 1;
		if (digit != 0U)
			nonzero = 1;

		/* The digit joins the number. */
		whole = whole * 10U + digit;
		if (whole > PARSE_MINUTES_MOST) {
			forever = 1;
			whole = PARSE_MINUTES_MOST;
		}
	}

	/* The part after a point, in nanoseconds. */
	fraction = 0;
	scale = PARSE_MINUTE / 10U;
	if (*cursor == '.') {
		cursor++;
		for (; *cursor >= '0' && *cursor <= '9'; cursor++) {
			digit = (uint64_t)(*cursor - '0');
			digits = 1;
			if (digit != 0U)
				nonzero = 1;

			/* The digit adds its part of a minute. */
			fraction += digit * scale;
			scale /= 10U;
		}
	}

	/* A number and nothing after it. */
	if (!digits || *cursor != '\0') {
		failed = parse_fail(parser, message);
		return failed;
	}

	/* Too large for the nanoseconds, or below zero, it does not end. */
	if (whole > (UINT64_MAX - fraction) / PARSE_MINUTE)
		forever = 1;

	/* Both mean that the memory does not end. */
	if (forever || (negative && nonzero)) {
		parser->rules->timeout = SUDOERS_TIMEOUT_FOREVER;
		return 0;
	}

	/* Succeeded: the setting holds. */
	parser->rules->timeout = whole * PARSE_MINUTE + fraction;
	return 0;
}

/* Takes secure_path: absolute directories between colons, without "." or "..". */
static int
parse_secure_path(
	struct parser *parser,
	size_t offset)
{
	static const char *const message = "expected absolute directories separated by ':' in secure_path";
	const char *element;
	const char *component;
	const char *end;
	size_t length;
	int failed;

	/* Each directory between the colons. */
	element = parser->rules->text + offset;
	for (;;) {
		if (element[0] != '/') {
			failed = parse_fail(parser, message);
			return failed;
		}

		/* Each part of it between the slashes. */
		component = element;
		while (*component == '/') {
			component++;
			end = component;
			while (*end != '\0' && *end != '/' && *end != ':')
				end++;

			/* The length of the part. */
			length = (size_t)(end - component);
			if (length == 1U && component[0] == '.') {
				failed = parse_fail(parser, message);
				return failed;
			}

			/* Nor "..". */
			if (length == 2U && component[0] == '.' && component[1] == '.') {
				failed = parse_fail(parser, message);
				return failed;
			}

			/* On to the next part. */
			component = end;
		}

		/* The next directory, or the end. */
		if (*component == '\0')
			break;

		/* Past the colon. */
		element = component + 1;
	}

	/* Succeeded: the path holds. */
	parser->rules->secure_path = offset;
	parser->rules->secure_path_set = 1;
	return 0;
}

/* Reads a word into the text with its backslashes taken off, up to a blank or a byte of stop. */
static int
parse_word(
	struct parser *parser,
	const char *stop,
	const char *escapable,
	size_t *offset)
{
	const char *ends;
	const char *escaped;
	char byte;
	int failed;

	/* The word begins where the text ends now. */
	*offset = parser->rules->text_used;
	for (;;) {
		byte = *parser->cursor;
		if (byte == '\0' || byte == ' ' || byte == '\t')
			break;

		/* Or a byte that ends a word here. */
		ends = strchr(stop, byte);
		if (ends != NULL)
			break;

		/* A backslash quotes one byte that would mean something. */
		if (byte == '\\') {
			byte = parser->cursor[1];
			escaped = NULL;
			if (byte != '\0')
				escaped = strchr(escapable, byte);

			/* Only the bytes with a meaning may be quoted. */
			if (escaped == NULL) {
				failed = parse_fail(parser, "expected , : = \\, a space or # after a backslash");
				return failed;
			}

			/* Past the backslash. */
			parser->cursor++;
		}

		/* The byte joins the word. */
		failed = parse_text_add(parser, byte);
		if (failed != 0)
			return -1;

		/* Past it. */
		parser->cursor++;
	}

	/* Succeeded: the word, which may be empty. */
	failed = parse_text_add(parser, '\0');
	if (failed != 0)
		return failed;

	/* Succeeded: the word is kept. */
	return 0;
}

/* Adds one byte to the text of the rules. */
static int
parse_text_add(
	struct parser *parser,
	char byte)
{
	struct sudoers *rules;
	int failed;

	/* Room for it. */
	rules = parser->rules;
	if (rules->text_used == SUDOERS_TEXT_MAX) {
		failed = parse_fail(parser, "the file is too large for sudo");
		return failed;
	}

	/* It goes at the end. */
	rules->text[rules->text_used] = byte;
	rules->text_used++;

	/* Succeeded: the byte is kept. */
	return 0;
}

/* Adds one name of a list. */
static int
parse_item_add(
	struct parser *parser,
	int kind,
	int negated,
	size_t name)
{
	struct sudoers *rules;
	struct sudoers_item *item;
	int failed;

	/* Room for it. */
	rules = parser->rules;
	if (rules->item_count == SUDOERS_ITEMS_MAX) {
		failed = parse_fail(parser, "the file is too large for sudo");
		return failed;
	}

	/* The entry for the name. */
	item = &rules->items[rules->item_count];
	item->kind = kind;
	item->negated = negated;
	item->name = name;
	rules->item_count++;

	/* Succeeded: the name is kept. */
	return 0;
}

/* Reads the "!" before a name or a command: 1 for an odd number of them. */
static int
parse_negations(
	struct parser *parser)
{
	int negated;

	/* Each "!" turns the meaning round. */
	negated = 0;
	while (*parser->cursor == '!') {
		negated = !negated;
		parser->cursor++;
		parse_blanks(parser);
	}

	/* Succeeded: whether it is turned. */
	return negated;
}

/* Passes over spaces and tabs. */
static void
parse_blanks(
	struct parser *parser)
{
	/* Each blank. */
	while (*parser->cursor == ' ' || *parser->cursor == '\t')
		parser->cursor++;
}

/* The length of the letters, digits and "_" a text begins with. */
static size_t
parse_keyword(
	const char *text)
{
	size_t length;
	char byte;

	/* Each byte of a word. */
	for (length = 0; text[length] != '\0'; length++) {
		byte = text[length];
		if (byte >= 'a' && byte <= 'z')
			continue;

		/* The upper case letters. */
		if (byte >= 'A' && byte <= 'Z')
			continue;

		/* The digits. */
		if (byte >= '0' && byte <= '9')
			continue;

		/* And "_". */
		if (byte == '_')
			continue;

		/* Any other byte ends the word. */
		break;
	}

	/* Succeeded: where the word ends. */
	return length;
}

/* Tells whether length bytes are exactly word. */
static int
parse_keyword_is(
	const char *text,
	size_t length,
	const char *word)
{
	size_t wanted;
	int differs;

	/* The same length and bytes. */
	wanted = strlen(word);
	if (length != wanted)
		return 0;

	/* The same bytes. */
	differs = memcmp(text, word, wanted);
	if (differs != 0)
		return 0;

	/* Succeeded: it is the word. */
	return 1;
}

/* Tells whether a path or an argument is a pattern. */
static int
parse_wild(
	const char *word)
{
	const char *found;

	/* A shell pattern, or a regular expression. */
	found = strpbrk(word, "*?[");
	if (found != NULL)
		return 1;

	/* A regular expression begins with "^". */
	if (word[0] == '^')
		return 1;

	/* Succeeded: it stands for itself. */
	return 0;
}
