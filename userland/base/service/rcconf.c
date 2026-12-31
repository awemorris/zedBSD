/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements shared userland service rcconf support.
 */

#define _POSIX_C_SOURCE 200809L
#include "userland/base/service/rcconf.h"

#include "userland/base/service/service-config.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef RCCONF_WRITE
#define RCCONF_WRITE write
#endif
#ifndef RCCONF_FSYNC
#define RCCONF_FSYNC fsync
#endif
#ifndef RCCONF_RENAME
#define RCCONF_RENAME rename
#endif
#ifndef RCCONF_UNLINK
#define RCCONF_UNLINK unlink
#endif

#define RCCONF_PATH_CAPACITY 4096

/* The largest /etc/rc.conf a writer takes into memory. */
#define RCCONF_FILE_CAPACITY (1024 * 1024)

/* Room for the lines one edit can add. */
#define RCCONF_EDIT_CAPACITY 2048

enum scalar_kind {
	SCALAR_STRING,
	SCALAR_BOOLEAN,
	SCALAR_INTEGER,
};

struct scalar {
	enum scalar_kind kind;
	const char *string;
	int boolean;
	uint64_t integer;
};

/* One change a writer makes to /etc/rc.conf. */
struct rcconf_edit {
	const char *defaults_path;	/* read for a service the file does not name */
	const char *service;
	const char *setting;		/* NULL changes enabled */
	const char *value;		/* NULL removes the setting */
	int enabled;
};

/*
 * Where the lines an edit acts on stand in the text, as offsets.  An end of
 * zero says that there is no such line: every line ends past the first byte.
 */
struct rcconf_lines {
	size_t services_end;		/* past the last line of services: that means something */
	size_t service_end;		/* past the service's last such line */
	size_t settings_end;		/* past the last such line of its settings: */
	size_t enabled_start;
	size_t enabled_end;
	size_t setting_start;
	size_t setting_end;
};

static int string_representable(const char *text, size_t capacity);
static size_t bounded_length(const char *text, size_t capacity);
static int plain_string(const char *text);
static int decimal_string(const char *text);
static int plain_character(int character);
static int parse_stream(FILE *stream, struct rcconf_model *destination, const struct rcconf_model *base, int final);
static int load_layer(const char *path, struct rcconf_model *destination, const struct rcconf_model *base, int final);
static int read_yaml_line(FILE *stream, char *line, size_t capacity);
static int parse_scalar(char *text, struct scalar *scalar);
static int copy_string(char *destination, size_t capacity, const char *source);
static struct rcconf_service *find_service(struct rcconf_model *model, const char *name);
static struct rcconf_setting *find_setting(struct rcconf_service *service, const char *name);
static const struct rcconf_service *find_service_const(const struct rcconf_model *model, const char *name);
static const struct rcconf_setting *find_setting_const(const struct rcconf_service *service, const char *name);
static int lock_configuration(const char *path);
static int open_temporary(const char *path, char *temporary, size_t capacity);
static int update_file(const char *path, const struct rcconf_edit *edit);
static int read_text(const char *path, char **text, size_t *length, struct stat *information);
static void find_lines(const char *text, size_t length, const struct rcconf_edit *edit, struct rcconf_lines *lines);
static int line_key_is(const char *content, size_t length, const char *key);
static int enabled_by_defaults(const struct rcconf_edit *edit, const char *path, struct rcconf_model *model, int *enabled);
static int edit_text(const struct rcconf_edit *edit, const struct rcconf_lines *lines, int enabled_if_new, const char *text, size_t length, char *output, size_t *output_length);
static void format_value(const char *value, char *output, size_t capacity);
static const char *line_terminator(const char *text, size_t start, size_t end);
static void splice_text(const char *text, size_t length, size_t start, size_t end, const char *insert, char *output, size_t *output_length);
static int write_file(int descriptor, const char *data, size_t length, const struct stat *information);
static int verify_edit(const char *path, const struct rcconf_edit *edit, struct rcconf_model *model);

/*
 * Implements the rcconf model init operation.
 */
void
rcconf_model_init(
	struct rcconf_model *model)
{
	/* Handles the model availability. */
	if (model == NULL)
		return;
	memset(model, 0, sizeof(*model));
	model->version = RCCONF_VERSION;
}

/*
 * Implements the rcconf model validate operation.
 */
int
rcconf_model_validate(
	const struct rcconf_model *model)
{
	const struct rcconf_setting *setting;
	const struct rcconf_service *service;
	size_t service_index, other_service, setting_index, other_setting;

	/* Handles a failed string representable operation. */
	if (model == NULL || model->version != RCCONF_VERSION ||
	    model->service_count > RCCONF_SERVICE_MAX ||
	    model->hostname[0] == '\0' ||
	    !string_representable(model->hostname, sizeof(model->hostname)))
		goto invalid;

	/* Process each remaining element. */
	for (service_index = 0; service_index < model->service_count;
	     service_index++) {
		service = &model->services[service_index];

		/* Handles a failed service name valid operation. */
		if (!service_name_valid(service->name) ||
		    service->enabled < 0 || service->enabled > 1 ||
		    service->optional < 0 || service->optional > 1 ||
		    service->setting_count > RCCONF_SETTING_MAX)
			goto invalid;

		/* Process each remaining element. */
		for (other_service = 0; other_service < service_index;
		     other_service++) {
			/* Selects the matching value. */
			if (strcmp(model->services[other_service].name,
				   service->name) == 0)
				goto invalid;
		}

		/* Process each remaining element. */
		for (setting_index = 0; setting_index < service->setting_count;
		     setting_index++) {
			setting = &service->settings[setting_index];

			/* Handles a failed service name valid operation. */
			if (!service_name_valid(setting->name) ||
			    !string_representable(setting->value,
						  sizeof(setting->value)))
				goto invalid;

			/* Process each remaining element. */
			for (other_setting = 0; other_setting < setting_index;
			     other_setting++) {
				/* Selects the matching value. */
				if (strcmp(
					service->settings[other_setting].name,
					setting->name) == 0)
					goto invalid;
			}
		}
	}

	/* Reports successful completion. */
	return 0;

invalid:
	errno = EINVAL;

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the rcconf load operation.
 */
int
rcconf_load(
	const char *path,
	struct rcconf_model *model)
{
	int status;

	/* A load needs a file to read and a model to put it in. */
	if (path == NULL || model == NULL) {
		errno = EINVAL;

		/* Reports the missing argument. */
		return -1;
	}

	/* Reads the one file as a complete configuration. */
	status = load_layer(path, model, NULL, 1);

	/* Passes on why the file could not be read. */
	if (status != 0)
		return -1;

	/* Succeeded: the model holds the file. */
	return 0;
}

/*
 * Implements the rcconf load merged operation.
 *
 * The release's defaults come first and the machine's own file lays its keys
 * over them one by one, so the machine file need only name what differs.
 * A missing defaults file is no mistake: it is how a system from before the
 * defaults existed looks.  A missing machine file is none either, when the
 * defaults alone make a configuration.
 */
int
rcconf_load_merged(
	const char *defaults_path,
	const char *path,
	struct rcconf_model *model)
{
	struct rcconf_model *defaults, *merged;
	int status, saved_errno, have_defaults;

	/* A load needs both files' names and a model to put them in. */
	if (defaults_path == NULL || path == NULL || model == NULL) {
		errno = EINVAL;

		/* Reports the missing argument. */
		return -1;
	}

	/* The models are too large for the stack. */
	defaults = malloc(sizeof(*defaults));
	merged = malloc(sizeof(*merged));
	if (defaults == NULL || merged == NULL) {
		saved_errno = errno;
		free(defaults);
		free(merged);
		errno = saved_errno;

		/* Reports that the models could not be allocated. */
		return -1;
	}
	rcconf_model_init(defaults);
	have_defaults = 0;

	/* Reads the release's defaults, the layer below the machine's file. */
	status = load_layer(defaults_path, defaults, NULL, 0);
	if (status == 0) {
		have_defaults = 1;
	} else if (errno != ENOENT) {
		saved_errno = errno;
		free(defaults);
		free(merged);
		errno = saved_errno;

		/* Reports defaults that exist but cannot be used. */
		return -1;
	}

	/* Lays the machine's file over the defaults. */
	status = load_layer(path, merged, defaults, 1);
	saved_errno = errno;

	/* Falls back to the defaults alone when the machine has no file. */
	if (status != 0 && saved_errno == ENOENT && have_defaults) {
		*merged = *defaults;
		status = rcconf_model_validate(merged);

		/* Defaults that are not a whole configuration leave the machine file missing. */
		if (status != 0)
			saved_errno = ENOENT;
	}
	free(defaults);

	/* Reports why the configuration could not be read. */
	if (status != 0) {
		free(merged);
		errno = saved_errno;

		return -1;
	}
	*model = *merged;
	free(merged);

	/* Succeeded: the model holds the defaults under the machine's file. */
	return 0;
}

/*
 * Implements the rcconf load system operation.
 */
int
rcconf_load_system(
	struct rcconf_model *model)
{
	int status;

	/* Reads the system's two files, the defaults and /etc/rc.conf. */
	status = rcconf_load_merged(RCCONF_DEFAULTS_PATH, RCCONF_PATH, model);

	/* Passes on why the configuration could not be read. */
	if (status != 0)
		return -1;

	/* Succeeded: the model holds the system's configuration. */
	return 0;
}

/*
 * Makes the policy of a boot whose configuration cannot be read: what the
 * release's defaults say, or nothing when they cannot be read either, with
 * this one service enabled.  The model names no host and is not validated.
 */
void
rcconf_load_fallback(
	const char *defaults_path,
	const char *service,
	struct rcconf_model *model)
{
	struct rcconf_service *found;

	/* The defaults alone; a file that cannot be used leaves the model empty. */
	rcconf_model_init(model);
	(void)load_layer(defaults_path, model, NULL, 0);

	/* The service is added when the defaults do not name it, in an emptied model if they fill it. */
	found = find_service(model, service);
	if (found == NULL) {
		if (model->service_count == RCCONF_SERVICE_MAX)
			rcconf_model_init(model);
		found = &model->services[model->service_count++];
		memset(found, 0, sizeof(*found));
		(void)snprintf(found->name, sizeof(found->name), "%s", service);
	}
	found->enabled = 1;
}

/*
 * Implements the rcconf service enabled operation.
 */
int
rcconf_service_enabled(
	const struct rcconf_model *model,
	const char *name,
	int *enabled)
{
	const struct rcconf_service *service;

	/* Handles a failed service name valid operation. */
	if (model == NULL || !service_name_valid(name) || enabled == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	service = find_service_const(model, name);

	/* Handles the service availability. */
	if (service == NULL) {
		errno = ENOENT;

		/* Reports operation failure. */
		return -1;
	}
	*enabled = service->enabled;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the rcconf service optional operation.
 *
 * Reports whether a service was written down as one that may not be
 * installed, so that a caller can tell a name it cannot find because a
 * package was left out from one it cannot find because it is wrong.
 */
int
rcconf_service_optional(
	const struct rcconf_model *model,
	const char *name,
	int *optional)
{
	const struct rcconf_service *service;

	/* Handles a failed service name valid operation. */
	if (model == NULL || !service_name_valid(name) || optional == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	service = find_service_const(model, name);

	/* Handles the service availability. */
	if (service == NULL) {
		errno = ENOENT;

		/* Reports operation failure. */
		return -1;
	}
	*optional = service->optional;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the rcconf setting get operation.
 */
int
rcconf_setting_get(
	const struct rcconf_model *model,
	const char *service_name,
	const char *setting_name,
	char *output,
	size_t capacity)
{
	int function_result;
	const struct rcconf_service *service;
	const struct rcconf_setting *setting;

	/* Handles a failed service name valid operation. */
	if (model == NULL || !service_name_valid(service_name) ||
	    !service_name_valid(setting_name) || output == NULL ||
	    capacity == 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	service = find_service_const(model, service_name);
	setting =
	    service != NULL ? find_setting_const(service, setting_name) : NULL;

	/* Handles the setting availability. */
	if (setting == NULL) {
		errno = ENOENT;

		/* Reports operation failure. */
		return -1;
	}

	/* Obtains the copy string result. */
	function_result = copy_string(output, capacity, setting->value);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Reads a word that switches something on or off, as every setting of that
 * kind is written.
 */
int
rcconf_switch_parse(
	const char *text,
	int *on)
{
	static const struct {
		const char *word;
		int on;
	} words[] = {
		{ "on", 1 }, { "yes", 1 }, { "true", 1 }, { "1", 1 },
		{ "off", 0 }, { "no", 0 }, { "false", 0 }, { "0", 0 }
	};
	size_t index;
	int difference;

	/* Finds the word among the ways to write on and off. */
	for (index = 0; index < sizeof(words) / sizeof(words[0]); index++) {
		difference = strcmp(text, words[index].word);
		if (difference == 0) {
			*on = words[index].on;
			return 0;
		}
	}

	/* The text is neither. */
	errno = EINVAL;
	return -1;
}

/*
 * Reports whether a setting of a service is on.  One that is not set, or
 * that is written neither on nor off, is as the caller's default says.
 */
int
rcconf_setting_on(
	const struct rcconf_model *model,
	const char *service_name,
	const char *setting_name,
	int otherwise)
{
	char value[RCCONF_SETTING_VALUE_CAPACITY];
	int error;
	int on;

	/* The value as the configuration has it. */
	error = rcconf_setting_get(model, service_name, setting_name, value, sizeof(value));
	if (error != 0)
		return otherwise;

	/* What the value says. */
	error = rcconf_switch_parse(value, &on);
	if (error != 0)
		return otherwise;

	/* Reports what the configuration says. */
	return on;
}

/*
 * Sets or removes one setting of a service in /etc/rc.conf.
 *
 * Only the line of that setting is written, so comments and every other line
 * stay as they are.  A service the file does not name is added with the
 * enabled state the release's defaults give it.  A NULL value removes the
 * setting.  A value that cannot be written in the file fails with EILSEQ.
 */
int
rcconf_set_setting(
	const char *defaults_path,
	const char *path,
	const char *service,
	const char *setting,
	const char *value)
{
	struct rcconf_edit edit;
	int service_named;
	int setting_named;
	int writable;
	int status;

	/* A change needs both files' names and names the file can hold. */
	service_named = service_name_valid(service);
	setting_named = service_name_valid(setting);
	if (defaults_path == NULL || path == NULL || !service_named || !setting_named) {
		errno = EINVAL;
		return -1;
	}

	/* A value that no line of the file can carry is told apart from a failed write. */
	writable = 1;
	if (value != NULL)
		writable = string_representable(value, RCCONF_SETTING_VALUE_CAPACITY);
	if (!writable) {
		errno = EILSEQ;
		return -1;
	}

	/* Edits the file. */
	memset(&edit, 0, sizeof(edit));
	edit.defaults_path = defaults_path;
	edit.service = service;
	edit.setting = setting;
	edit.value = value;
	status = update_file(path, &edit);
	if (status != 0)
		return -1;

	/* Succeeded: the file says so, and nothing else of it changed. */
	return 0;
}

/*
 * Sets whether a service starts at boot in /etc/rc.conf.
 *
 * Only the line of that state is written, or the service is added with it.
 */
int
rcconf_set_enabled(
	const char *path,
	const char *service,
	int enabled)
{
	struct rcconf_edit edit;
	int named;
	int status;

	/* A change needs a name the file can hold and a state. */
	named = service_name_valid(service);
	if (path == NULL || !named || (enabled != 0 && enabled != 1)) {
		errno = EINVAL;
		return -1;
	}

	/* Edits the file. */
	memset(&edit, 0, sizeof(edit));
	edit.service = service;
	edit.enabled = enabled;
	status = update_file(path, &edit);
	if (status != 0)
		return -1;

	/* Succeeded: the file says so, and nothing else of it changed. */
	return 0;
}

/* Supports the string representable operation. */
static int
string_representable(
	const char *text,
	size_t capacity)
{
	int function_result;
	unsigned char character;
	size_t index, length;
	int single_quote, double_quote;

	length = bounded_length(text, capacity);
	single_quote = 0;
	double_quote = 0;

	/* Checks the current data length. */
	if (length == capacity)
		return 0;

	/* Process each remaining element. */
	for (index = 0; index < length; index++) {
		character = (unsigned char)text[index];

		/* Classifies the current input character. */
		if (character < 0x20 || character > 0x7e)
			return 0;

		/* Classifies the current input character. */
		if (character == '\'')
			single_quote = 1;

		/* Classifies the current input character. */
		if (character == '"')
			double_quote = 1;
	}

	/* Computes the function result. */
	function_result = plain_string(text) || !single_quote || !double_quote;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the bounded length operation. */
static size_t
bounded_length(
	const char *text,
	size_t capacity)
{
	size_t length;

	/* Handles the text availability. */
	if (text == NULL)
		return capacity;

	/* Process each remaining element. */
	for (length = 0; length < capacity && text[length] != '\0'; length++)
		;

	/* Returns the computed result. */
	return length;
}

/* Supports the plain string operation. */
static int
plain_string(
	const char *text)
{
	size_t index;

	/* Handles a failed decimal string operation. */
	if (*text == '\0' || strcmp(text, "true") == 0 ||
	    strcmp(text, "false") == 0 || decimal_string(text))

		/* Reports successful completion. */
		return 0;

	/* Process each remaining element. */
	for (index = 0; text[index] != '\0'; index++) {
		/* Handles a failed plain character operation. */
		if (!plain_character((unsigned char)text[index]))
			return 0;
	}

	/* Reports operation failure. */
	return 1;
}

/* Supports the decimal string operation. */
static int
decimal_string(
	const char *text)
{
	size_t index;

	/* Validates the current text. */
	if (*text == '\0')
		return 0;

	/* Process each remaining element. */
	for (index = 0; text[index] != '\0'; index++) {
		/* Handles a failed isdigit operation. */
		if (!isdigit((unsigned char)text[index]))
			return 0;
	}

	/* Reports operation failure. */
	return 1;
}

/* Supports the plain character operation. */
static int
plain_character(
	int character)
{
	int function_result;

	/* Computes the function result. */
	function_result = isalnum((unsigned char)character) || character == '.' ||
	       character == '_' || character == '-' || character == '/' ||
	       character == ':';

	/* Returns the computed result. */
	return function_result;
}

/*
 * Supports the load layer operation: parses one file over base (NULL for none)
 * into destination.  A final layer must be a complete configuration; a
 * lower one is checked once the layers are merged.
 */
static int
load_layer(
	const char *path,
	struct rcconf_model *destination,
	const struct rcconf_model *base,
	int final)
{
	struct rcconf_model *parsed;
	FILE *stream;
	int status, close_status, saved_errno;

	/* Opens the file; a missing one is the caller's to tell apart. */
	stream = fopen(path, "r");
	if (stream == NULL)
		return -1;

	/* The model is too large for the stack. */
	parsed = malloc(sizeof(*parsed));
	if (parsed == NULL) {
		saved_errno = errno;
		(void)fclose(stream);
		errno = saved_errno;

		/* Reports that the model could not be allocated. */
		return -1;
	}

	/* Parses the file over the layer below it. */
	status = parse_stream(stream, parsed, base, final);
	saved_errno = errno;

	/* Closes the file; a failed close spoils a parse that went well. */
	close_status = fclose(stream);
	if (close_status != 0 && status == 0) {
		status = -1;
		saved_errno = errno;
	}
	if (status != 0) {
		free(parsed);
		errno = saved_errno;

		/* Reports why the file could not be used. */
		return -1;
	}
	*destination = *parsed;
	free(parsed);

	/* Succeeded: the destination holds the file over its base. */
	return 0;
}

/* Supports the parse stream operation. */
static int
parse_stream(
	FILE *stream,
	struct rcconf_model *destination,
	const struct rcconf_model *base,
	int final)
{
	struct rcconf_service *service;
	char *content, *colon, *value;
	size_t indent;
	int mapping;
	size_t index;
	struct rcconf_model *model;
	char line[RCCONF_LINE_CAPACITY];
	unsigned char defined[RCCONF_SERVICE_MAX] = {0};
	unsigned char setting_defined[RCCONF_SERVICE_MAX][RCCONF_SETTING_MAX] = {{0}};
	struct rcconf_setting *setting;
	unsigned char enabled_seen[RCCONF_SERVICE_MAX] = {0};
	unsigned char optional_seen[RCCONF_SERVICE_MAX] = {0};
	unsigned char settings_seen[RCCONF_SERVICE_MAX] = {0};
	size_t current_service;
	int seen_version, seen_hostname, seen_services;
	int in_services, in_settings, failed;
	int line_result;
	struct scalar scalar;

	current_service = SIZE_MAX;
	seen_version = 0;
	seen_hostname = 0;
	seen_services = 0;
	in_services = 0;
	in_settings = 0;
	failed = 0;

	model = malloc(sizeof(*model));

	/* Handles the model availability. */
	if (model == NULL)
		return -1;

	/* Handles the layer this file is laid over. */
	if (base != NULL)
		*model = *base;
	else
		rcconf_model_init(model);

	/* Process each remaining element. */
	while ((line_result = read_yaml_line(stream, line, sizeof(line))) > 0) {
		memset(&scalar, 0, sizeof(scalar));
		value = NULL;
		indent = 0;

		/* Handles a failed strchr operation. */
		if (strchr(line, '\t') != NULL) {
			errno = EINVAL;
			failed = 1;
			break;
		}
		while (line[indent] == ' ')
			indent++;
		content = line + indent;

		/* Handles the content condition. */
		if (*content == '\0' || *content == '#')
			continue;

		/* Handles the indent condition. */
		if ((indent & 1U) != 0 || indent > 6) {
			errno = EINVAL;
			failed = 1;
			break;
		}
		colon = strchr(content, ':');

		/* Handles the colon availability. */
		if (colon == NULL || colon == content) {
			errno = EINVAL;
			failed = 1;
			break;
		}
		*colon = '\0';
		mapping = colon[1] == '\0';

		/* Handles the mapping condition. */
		if (!mapping) {
			/* Handles the colon condition. */
			if (colon[1] != ' ' || colon[2] == '\0' ||
			    colon[2] == ' ') {
				errno = EINVAL;
				failed = 1;
				break;
			}
			value = colon + 2;

			/* Handles a failed parse scalar operation. */
			if (parse_scalar(value, &scalar) != 0) {
				failed = 1;
				break;
			}
		}

		/* Handles the indent condition. */
		if (indent == 0) {
			current_service = SIZE_MAX;
			in_services = 0;
			in_settings = 0;

			/* Selects the matching value. */
			if (strcmp(content, "version") == 0 && !mapping &&
			    !seen_version && scalar.kind == SCALAR_INTEGER &&
			    scalar.integer == RCCONF_VERSION) {
				seen_version = 1;
			} else if (strcmp(content, "hostname") == 0 &&
				   !mapping && !seen_hostname &&
				   scalar.kind == SCALAR_STRING &&
				   copy_string(model->hostname,
					       sizeof(model->hostname),
					       scalar.string) == 0) {
				seen_hostname = 1;
			} else if (strcmp(content, "services") == 0 &&
				   mapping && !seen_services) {
				seen_services = 1;
				in_services = 1;
			} else {
				errno = EINVAL;
				failed = 1;
				break;
			}
			continue;
		}

		/* Handles the in services condition. */
		if (!in_services) {
			errno = EINVAL;
			failed = 1;
			break;
		}

		/* Handles the indent condition. */
		if (indent == 2) {
			in_settings = 0;

			/* Handles a failed service name valid operation. */
			if (!mapping || !service_name_valid(content)) {
				errno = EINVAL;
				failed = 1;
				break;
			}
			service = find_service(model, content);

			/* A service named twice in one file is a mistake; one the layer below has is overridden. */
			if (service != NULL &&
			    defined[service - model->services]) {
				errno = EINVAL;
				failed = 1;
				break;
			}

			/* A service the layer below lacks is added, within the limit of the merged model. */
			if (service == NULL) {
				if (model->service_count == RCCONF_SERVICE_MAX) {
					errno = EINVAL;
					failed = 1;
					break;
				}
				service = &model->services[model->service_count++];
				memset(service, 0, sizeof(*service));
				strcpy(service->name, content);
			}
			current_service = (size_t)(service - model->services);
			defined[current_service] = 1;
			continue;
		}

		/* Handles the current service condition. */
		if (current_service == SIZE_MAX) {
			errno = EINVAL;
			failed = 1;
			break;
		}
		service = &model->services[current_service];

		/* Handles the indent condition. */
		if (indent == 4) {
			in_settings = 0;

			/* Selects the matching value. */
			if (strcmp(content, "enabled") == 0 && !mapping &&
			    !enabled_seen[current_service] &&
			    scalar.kind == SCALAR_BOOLEAN) {
				service->enabled = scalar.boolean;
				enabled_seen[current_service] = 1;
			} else if (strcmp(content, "optional") == 0 &&
				   !mapping &&
				   !optional_seen[current_service] &&
				   scalar.kind == SCALAR_BOOLEAN) {
				service->optional = scalar.boolean;
				optional_seen[current_service] = 1;
			} else if (strcmp(content, "settings") == 0 &&
				   mapping && !settings_seen[current_service]) {
				in_settings = 1;
				settings_seen[current_service] = 1;
			} else {
				errno = EINVAL;
				failed = 1;
				break;
			}
			continue;
		}

		/*
		 * A setting line needs a name and a value.  A name nobody here
		 * knows is kept all the same: it may be of another release, and
		 * the logins and the network must not go down for it.
		 */
		if (!in_settings || mapping || !service_name_valid(content)) {
			errno = EINVAL;
			failed = 1;
			break;
		}
		setting = find_setting(service, content);

		/* A setting named twice in one file is a mistake. */
		if (setting != NULL &&
		    setting_defined[current_service][setting - service->settings]) {
			errno = EINVAL;
			failed = 1;
			break;
		}

		/* A setting the layer below has takes this file's value. */
		if (setting != NULL) {
			if (copy_string(setting->value, sizeof(setting->value),
					scalar.string) != 0) {
				failed = 1;
				break;
			}
			setting_defined[current_service]
				       [setting - service->settings] = 1;
			continue;
		}

		/* A new setting needs room among the service's settings. */
		if (service->setting_count == RCCONF_SETTING_MAX) {
			errno = EINVAL;
			failed = 1;
			break;
		}

		/* Handles a failed copy string operation. */
		if (copy_string(service->settings[service->setting_count].name,
				sizeof(service->settings[0].name),
				content) != 0 ||
		    copy_string(service->settings[service->setting_count].value,
				sizeof(service->settings[0].value),
				scalar.string) != 0) {
			failed = 1;
			break;
		}
		setting_defined[current_service][service->setting_count] = 1;
		service->setting_count++;
	}

	/* Handles the line result condition. */
	if (line_result < 0) {
		failed = 1;
	}

	/* Handles an operation failure. */
	if (!failed && (!seen_version || !seen_services ||
			(final && !seen_hostname))) {
		errno = EINVAL;
		failed = 1;
	}

	/* Handles an operation failure. */
	if (!failed) {
		/* Process each remaining element. */
		for (index = 0; index < model->service_count; index++) {
			/* Handles the enabled seen condition. */
			if (defined[index] && !enabled_seen[index]) {
				errno = EINVAL;
				failed = 1;
				break;
			}
		}
	}

	/* Only a final layer is a whole configuration; a lower one is checked once merged. */
	if (!failed && final && rcconf_model_validate(model) != 0)
		failed = 1;

	/* Handles an operation failure. */
	if (failed) {
		free(model);

		/* Reports operation failure. */
		return -1;
	}
	*destination = *model;
	free(model);

	/* Reports successful completion. */
	return 0;
}

/* Supports the read yaml line operation. */
static int
read_yaml_line(
	FILE *stream,
	char *line,
	size_t capacity)
{
	size_t length;
	int character;

	length = 0;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		character = fgetc(stream);

		/* Handles the end-of-file condition. */
		if (character == EOF) {
			/* Handles an operation failure. */
			if (ferror(stream)) {
				errno = EIO;

				/* Reports operation failure. */
				return -1;
			}

			/* Checks the current data length. */
			if (length == 0)
				return 0;
			break;
		}

		/* Classifies the current input character. */
		if (character == '\n')
			break;

		/* Classifies the current input character. */
		if (character == '\0' || character < 0x20 || character > 0x7e) {
			/* Classifies the current input character. */
			if (character != '\r') {
				errno = EINVAL;

				/* Reports operation failure. */
				return -1;
			}
		}

		/* Checks the current data length. */
		if (length + 1 >= capacity) {
			errno = EOVERFLOW;

			/* Reports operation failure. */
			return -1;
		}
		line[length++] = (char)character;
	}

	/* Checks the current data length. */
	if (length != 0 && line[length - 1] == '\r')
		length--;
	line[length] = '\0';

	/* Handles a failed strchr operation. */
	if (strchr(line, '\r') != NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports operation failure. */
	return 1;
}

/* Supports the parse scalar operation. */
static int
parse_scalar(
	char *text,
	struct scalar *scalar)
{
	unsigned char character;
	int quote;
	unsigned int digit;
	size_t index, length;
	uint64_t number;

	number = 0;

	/* Handles the text availability. */
	if (text == NULL || scalar == NULL || *text == '\0')
		goto invalid;
	length = strlen(text);

	/* Validates the current text. */
	if (text[0] == '\'' || text[0] == '"') {
		quote = (unsigned char)text[0];

		/* Checks the current data length. */
		if (length < 2 || text[length - 1] != quote)
			goto invalid;
		text[length - 1] = '\0';
		text++;

		/* Process each remaining element. */
		for (index = 0; text[index] != '\0'; index++) {
			character = (unsigned char)text[index];

			/* Classifies the current input character. */
			if (character < 0x20 || character > 0x7e ||
			    character == quote)
				goto invalid;
		}
		scalar->kind = SCALAR_STRING;
		scalar->string = text;

		/* Reports successful completion. */
		return 0;
	}

	/* Process each remaining element. */
	for (index = 0; text[index] != '\0'; index++) {
		/* Handles a failed plain character operation. */
		if (!plain_character((unsigned char)text[index]))
			goto invalid;
	}

	/* The text itself, which is the value of a setting whatever it looks like. */
	scalar->string = text;

	/* Selects the matching value. */
	if (strcmp(text, "true") == 0 || strcmp(text, "false") == 0) {
		scalar->kind = SCALAR_BOOLEAN;
		scalar->boolean = text[0] == 't';

		/* Reports successful completion. */
		return 0;
	}

	/* Handles the decimal string condition. */
	if (decimal_string(text)) {
		/* Process each remaining element. */
		for (index = 0; text[index] != '\0'; index++) {
			digit = (unsigned int)(text[index] - '0');

			/* Handles the number condition. */
			if (number > (UINT64_MAX - digit) / 10)
				goto invalid;
			number = number * 10 + digit;
		}
		scalar->kind = SCALAR_INTEGER;
		scalar->integer = number;

		/* Reports successful completion. */
		return 0;
	}
	scalar->kind = SCALAR_STRING;

	/* Reports successful completion. */
	return 0;

invalid:
	errno = EINVAL;

	/* Reports operation failure. */
	return -1;
}

/* Supports the copy string operation. */
static int
copy_string(
	char *destination,
	size_t capacity,
	const char *source)
{
	size_t length;

	length = bounded_length(source, capacity);

	/* Checks the current data length. */
	if (length == capacity) {
		errno = EOVERFLOW;

		/* Reports operation failure. */
		return -1;
	}
	memcpy(destination, source, length + 1);

	/* Reports successful completion. */
	return 0;
}

/* Supports the find service operation. */
static struct rcconf_service *
find_service(
	struct rcconf_model *model,
	const char *name)
{
	size_t index;

	/* Process each remaining element. */
	for (index = 0; index < model->service_count; index++) {
		/* Selects the matching value. */
		if (strcmp(model->services[index].name, name) == 0)
			return &model->services[index];
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the find setting operation. */
static struct rcconf_setting *
find_setting(
	struct rcconf_service *service,
	const char *name)
{
	size_t index;

	/* Process each remaining element. */
	for (index = 0; index < service->setting_count; index++) {
		/* Selects the matching value. */
		if (strcmp(service->settings[index].name, name) == 0)
			return &service->settings[index];
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the find service const operation. */
static const struct rcconf_service *
find_service_const(
	const struct rcconf_model *model,
	const char *name)
{
	size_t index;

	/* Process each remaining element. */
	for (index = 0; index < model->service_count; index++) {
		/* Selects the matching value. */
		if (strcmp(model->services[index].name, name) == 0)
			return &model->services[index];
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the find setting const operation. */
static const struct rcconf_setting *
find_setting_const(
	const struct rcconf_service *service,
	const char *name)
{
	size_t index;

	/* Process each remaining element. */
	for (index = 0; index < service->setting_count; index++) {
		/* Selects the matching value. */
		if (strcmp(service->settings[index].name, name) == 0)
			return &service->settings[index];
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the lock configuration operation. */
static int
lock_configuration(
	const char *path)
{
	int saved_errno_local;
	int saved_errno_local1;
	struct flock lock;
	char lock_path[RCCONF_PATH_CAPACITY];
	int descriptor;

	/* Handles a failed snprintf operation. */
	if (snprintf(lock_path, sizeof(lock_path), "%s.lock", path) >=
	    (int)sizeof(lock_path)) {
		errno = ENAMETOOLONG;

		/* Reports operation failure. */
		return -1;
	}
	descriptor = open(lock_path, O_RDWR | O_CREAT, 0600);

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -1;

	/* Handles a failed fchmod operation. */
	if (fchmod(descriptor, 0600) != 0) {
		saved_errno_local = errno;

		close(descriptor);
		errno = saved_errno_local;

		/* Reports operation failure. */
		return -1;
	}
	memset(&lock, 0, sizeof(lock));
	lock.l_type = F_WRLCK;
	lock.l_whence = SEEK_SET;

	/* Handles a failed fcntl operation. */
	if (fcntl(descriptor, F_SETLKW, &lock) != 0) {
		saved_errno_local1 = errno;

		close(descriptor);
		errno = saved_errno_local1;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return descriptor;
}

/* Supports the open temporary operation. */
static int
open_temporary(
	const char *path,
	char *temporary,
	size_t capacity)
{
	int descriptor;
	unsigned int attempt;

	/* Process each element required by the operation. */
	for (attempt = 0; attempt < 100; attempt++) {
		/* Handles a failed snprintf operation. */
		if (snprintf(temporary, capacity, "%s.tmp.%ld.%u", path,
			     (long)getpid(), attempt) >= (int)capacity) {
			errno = ENAMETOOLONG;

			/* Reports operation failure. */
			return -1;
		}
		descriptor = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0644);

		/* Checks the file descriptor. */
		if (descriptor >= 0)
			return descriptor;

		/* Handles the reported system error. */
		if (errno != EEXIST)
			return -1;
	}
	errno = EEXIST;

	/* Reports operation failure. */
	return -1;
}

/*
 * Makes one change to the file and leaves every other byte as it is.
 *
 * The lines are edited in memory under the lock, and the new file, with the
 * old one's mode and owner, takes its place only once it has been read back
 * as intended, so a failure leaves the old file whole.
 */
static int
update_file(
	const char *path,
	const struct rcconf_edit *edit)
{
	struct rcconf_model *model;
	struct rcconf_lines lines;
	struct stat information;
	char temporary[RCCONF_PATH_CAPACITY];
	char *text;
	char *edited;
	size_t length;
	size_t edited_length;
	int lock_descriptor;
	int output_descriptor;
	int temporary_exists;
	int enabled_if_new;
	int changed;
	int error;
	int status;
	int saved_errno;

	model = NULL;
	text = NULL;
	edited = NULL;
	length = 0;
	temporary_exists = 0;
	status = -1;

	/* Holds off every other writer until the new file is in place. */
	lock_descriptor = lock_configuration(path);
	if (lock_descriptor < 0)
		return -1;

	/* The model is too large for the stack. */
	model = malloc(sizeof(*model));
	if (model == NULL)
		goto done;

	/* A file that cannot be read as a configuration is left as it is. */
	error = rcconf_load(path, model);
	if (error != 0)
		goto done;

	/* Reads the text the edit works on and finds its lines. */
	error = read_text(path, &text, &length, &information);
	if (error != 0)
		goto done;
	find_lines(text, length, edit, &lines);

	/* A service the edit adds with a setting keeps the state the defaults give it. */
	enabled_if_new = 0;
	if (edit->setting != NULL && edit->value != NULL && lines.service_end == 0) {
		error = enabled_by_defaults(edit, path, model, &enabled_if_new);
		if (error != 0)
			goto done;
	}

	/* Makes room for the lines an edit can add, and edits. */
	edited = malloc(length + RCCONF_EDIT_CAPACITY);
	if (edited == NULL)
		goto done;
	changed = edit_text(edit, &lines, enabled_if_new, text, length, edited, &edited_length);

	/* Removing what the file does not have writes nothing. */
	if (changed == 0) {
		status = 0;
		goto done;
	}

	/* Writes the new text beside the file. */
	output_descriptor = open_temporary(path, temporary, sizeof(temporary));
	if (output_descriptor < 0)
		goto done;
	temporary_exists = 1;
	error = write_file(output_descriptor, edited, edited_length, &information);
	if (error != 0)
		goto done;

	/* Reads the new file back before it takes the old one's place. */
	error = verify_edit(temporary, edit, model);
	if (error != 0)
		goto done;

	/* Replaces the file in one step. */
	error = RCCONF_RENAME(temporary, path);
	if (error != 0)
		goto done;
	temporary_exists = 0;
	status = 0;

done:
	saved_errno = errno;

	/* A new file that did not take the old one's place is removed. */
	if (temporary_exists)
		(void)RCCONF_UNLINK(temporary);
	free(edited);
	free(text);
	free(model);
	(void)close(lock_descriptor);

	/* Reports why the file is as it was. */
	if (status != 0) {
		if (saved_errno == 0)
			saved_errno = EIO;
		errno = saved_errno;
		return -1;
	}

	/* Succeeded: the file holds the change. */
	return 0;
}

/* Reads the whole file, which is small, into memory the caller frees, and its mode and owner. */
static int
read_text(
	const char *path,
	char **text,
	size_t *length,
	struct stat *information)
{
	char *buffer;
	size_t size;
	size_t offset;
	ssize_t received;
	int descriptor;
	int error;
	int saved_errno;

	buffer = NULL;

	/* Opens the file and asks its size. */
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return -1;
	error = fstat(descriptor, information);
	if (error != 0)
		goto failed;
	if (information->st_size < 0 || information->st_size > RCCONF_FILE_CAPACITY) {
		errno = EFBIG;
		goto failed;
	}

	/* Reads it all. */
	size = (size_t)information->st_size;
	buffer = malloc(size + 1U);
	if (buffer == NULL)
		goto failed;
	offset = 0;
	while (offset < size) {
		received = read(descriptor, buffer + offset, size - offset);
		if (received < 0 && errno == EINTR)
			continue;
		if (received < 0)
			goto failed;
		if (received == 0)
			break;
		offset += (size_t)received;
	}
	(void)close(descriptor);
	*text = buffer;
	*length = offset;

	/* Succeeded: the caller holds the text. */
	return 0;

failed:
	saved_errno = errno;
	free(buffer);
	(void)close(descriptor);
	errno = saved_errno;
	return -1;
}

/*
 * Finds the lines an edit acts on.  Blank lines and comments mean nothing:
 * a new line goes after the last line of its block that does, so a comment
 * above the next block stays with it.
 */
static void
find_lines(
	const char *text,
	size_t length,
	const struct rcconf_edit *edit,
	struct rcconf_lines *lines)
{
	const char *content;
	const char *newline;
	size_t start;
	size_t end;
	size_t size;
	size_t indent;
	int in_services;
	int in_service;
	int in_settings;
	int matched;

	memset(lines, 0, sizeof(*lines));
	in_services = 0;
	in_service = 0;
	in_settings = 0;

	/* Takes one line at a time, with its newline where it has one. */
	for (start = 0; start < length; start = end) {
		newline = memchr(text + start, '\n', length - start);
		end = length;
		if (newline != NULL)
			end = (size_t)(newline - text) + 1U;

		/* The line without its end, and how far it is indented. */
		size = end - start;
		while (size != 0 && (text[start + size - 1U] == '\n' || text[start + size - 1U] == '\r'))
			size--;
		indent = 0;
		while (indent < size && text[start + indent] == ' ')
			indent++;

		/* Passes over a blank line and a comment. */
		if (indent == size || text[start + indent] == '#')
			continue;
		content = text + start + indent;
		size -= indent;

		/* A top-level key ends whatever block was open. */
		if (indent == 0) {
			in_services = line_key_is(content, size, "services");
			in_service = 0;
			in_settings = 0;
			if (in_services)
				lines->services_end = end;
			continue;
		}
		if (!in_services)
			continue;
		lines->services_end = end;

		/* A service's name opens its block. */
		if (indent == 2) {
			in_service = line_key_is(content, size, edit->service);
			in_settings = 0;
			if (in_service)
				lines->service_end = end;
			continue;
		}
		if (!in_service)
			continue;
		lines->service_end = end;

		/* The service's own keys. */
		if (indent == 4) {
			in_settings = line_key_is(content, size, "settings");
			if (in_settings)
				lines->settings_end = end;
			matched = line_key_is(content, size, "enabled");
			if (matched) {
				lines->enabled_start = start;
				lines->enabled_end = end;
			}

			continue;
		}

		/* A line of its settings. */
		if (!in_settings)
			continue;
		lines->settings_end = end;
		matched = 0;
		if (edit->setting != NULL)
			matched = line_key_is(content, size, edit->setting);
		if (matched) {
			lines->setting_start = start;
			lines->setting_end = end;
		}
	}
}

/* Reports whether a line's key, up to its colon, is this one. */
static int
line_key_is(
	const char *content,
	size_t length,
	const char *key)
{
	size_t key_length;
	int difference;

	/* The key and the colon after it must fit in the line. */
	key_length = strlen(key);
	if (length <= key_length || content[key_length] != ':')
		return 0;

	/* Compares the key itself. */
	difference = memcmp(content, key, key_length);
	if (difference != 0)
		return 0;

	/* Succeeded: the line is of that key. */
	return 1;
}

/* Reads whether a service /etc/rc.conf does not name is enabled, as the defaults have it. */
static int
enabled_by_defaults(
	const struct rcconf_edit *edit,
	const char *path,
	struct rcconf_model *model,
	int *enabled)
{
	int error;

	/* The configuration as it is now. */
	error = rcconf_load_merged(edit->defaults_path, path, model);
	if (error != 0)
		return -1;

	/* A service neither file names is not enabled. */
	*enabled = 0;
	error = rcconf_service_enabled(model, edit->service, enabled);
	if (error != 0 && errno != ENOENT)
		return -1;

	/* Succeeded: the state to add the service with. */
	return 0;
}

/*
 * Writes the text with the edit applied into output, which has room for the
 * text and RCCONF_EDIT_CAPACITY more.  Reports 0 when there is nothing to
 * change and 1 when output holds the new text.
 */
static int
edit_text(
	const struct rcconf_edit *edit,
	const struct rcconf_lines *lines,
	int enabled_if_new,
	const char *text,
	size_t length,
	char *output,
	size_t *output_length)
{
	char value[RCCONF_SETTING_VALUE_CAPACITY + 2];
	char insert[RCCONF_EDIT_CAPACITY / 2];
	const char *state;
	const char *terminator;
	size_t start;
	size_t end;
	int enabled;

	/* The word for the enabled state, of the edit or of a service it adds. */
	enabled = enabled_if_new;
	if (edit->setting == NULL)
		enabled = edit->enabled;
	state = "false";
	if (enabled)
		state = "true";

	/* The value as the file writes it. */
	value[0] = '\0';
	if (edit->value != NULL)
		format_value(edit->value, value, sizeof(value));

	/* Chooses the one place to change and what stands there afterwards. */
	insert[0] = '\0';
	if (edit->setting == NULL && lines->enabled_end != 0) {
		/* The state's line is replaced. */
		start = lines->enabled_start;
		end = lines->enabled_end;
		terminator = line_terminator(text, start, end);
		(void)snprintf(insert, sizeof(insert), "    enabled: %s%s", state, terminator);
	} else if (edit->setting == NULL) {
		/* The file does not name the service: it is added. */
		start = lines->services_end;
		end = start;
		(void)snprintf(insert, sizeof(insert), "  %s:\n    enabled: %s\n", edit->service, state);
	} else if (edit->value == NULL) {
		/* The setting's line is taken out. */
		if (lines->setting_end == 0)
			return 0;
		start = lines->setting_start;
		end = lines->setting_end;
	} else if (lines->setting_end != 0) {
		/* The setting's line is replaced. */
		start = lines->setting_start;
		end = lines->setting_end;
		terminator = line_terminator(text, start, end);
		(void)snprintf(insert, sizeof(insert), "      %s: %s%s", edit->setting, value, terminator);
	} else if (lines->settings_end != 0) {
		/* The service has settings: the line joins them. */
		start = lines->settings_end;
		end = start;
		(void)snprintf(insert, sizeof(insert), "      %s: %s\n", edit->setting, value);
	} else if (lines->service_end != 0) {
		/* The service has no settings yet. */
		start = lines->service_end;
		end = start;
		(void)snprintf(insert, sizeof(insert), "    settings:\n      %s: %s\n", edit->setting, value);
	} else {
		/* The file does not name the service: it is added with its setting. */
		start = lines->services_end;
		end = start;
		(void)snprintf(insert, sizeof(insert), "  %s:\n    enabled: %s\n    settings:\n      %s: %s\n", edit->service, state, edit->setting, value);
	}

	/* Puts the change into the text. */
	splice_text(text, length, start, end, insert, output, output_length);

	/* Succeeded: output holds the new text. */
	return 1;
}

/* Writes a value as a line of the file holds it, quoted when it must be. */
static void
format_value(
	const char *value,
	char *output,
	size_t capacity)
{
	const char *double_quote;
	char quote;
	int plain;

	/* A plain word needs no quotes. */
	plain = plain_string(value);
	if (plain) {
		(void)snprintf(output, capacity, "%s", value);
		return;
	}

	/* The quote the value does not hold encloses it. */
	quote = '"';
	double_quote = strchr(value, '"');
	if (double_quote != NULL)
		quote = '\'';
	(void)snprintf(output, capacity, "%c%s%c", quote, value, quote);
}

/* The end of a line as it stands: CR LF, LF, a lone CR or nothing. */
static const char *
line_terminator(
	const char *text,
	size_t start,
	size_t end)
{
	/* A line with a newline, with or without a carriage return before it. */
	if (end > start && text[end - 1U] == '\n') {
		if (end - start > 1U && text[end - 2U] == '\r')
			return "\r\n";
		return "\n";
	}

	/* The last line of a file that has no newline. */
	if (end > start && text[end - 1U] == '\r')
		return "\r";
	return "";
}

/* Replaces the bytes from start to end with insert; start equal to end adds lines there. */
static void
splice_text(
	const char *text,
	size_t length,
	size_t start,
	size_t end,
	const char *insert,
	char *output,
	size_t *output_length)
{
	size_t written;
	size_t count;

	/* The text before the change. */
	memcpy(output, text, start);
	written = start;

	/* Lines added after a last line without a newline need one first. */
	if (start == end && start != 0 && text[start - 1U] != '\n')
		output[written++] = '\n';

	/* The change, then the text after it. */
	count = strlen(insert);
	memcpy(output + written, insert, count);
	written += count;
	memcpy(output + written, text + end, length - end);
	written += length - end;
	*output_length = written;
}

/* Writes the new file's contents to the disk, with the old file's mode and owner, and closes it. */
static int
write_file(
	int descriptor,
	const char *data,
	size_t length,
	const struct stat *information)
{
	ssize_t written;
	size_t offset;
	uid_t user;
	int error;
	int saved_errno;

	/* The mode stays, and so does the owner when root, who can give a file away, writes it. */
	error = fchmod(descriptor, information->st_mode & 0777);
	if (error != 0)
		goto failed;
	user = geteuid();
	if (user == 0) {
		error = fchown(descriptor, information->st_uid, information->st_gid);
		if (error != 0)
			goto failed;
	}

	/* Writes every byte. */
	offset = 0;
	while (offset < length) {
		written = RCCONF_WRITE(descriptor, data + offset, length - offset);
		if (written > 0) {
			offset += (size_t)written;
			continue;
		}
		if (written < 0 && errno == EINTR)
			continue;
		if (written == 0)
			errno = EIO;
		goto failed;
	}

	/* The data is on the disk before the file takes its name. */
	error = RCCONF_FSYNC(descriptor);
	if (error != 0)
		goto failed;
	error = close(descriptor);
	if (error != 0)
		return -1;

	/* Succeeded: the file holds the data. */
	return 0;

failed:
	saved_errno = errno;
	(void)close(descriptor);
	errno = saved_errno;
	return -1;
}

/* Reads the new file back and checks that it says what the edit meant. */
static int
verify_edit(
	const char *path,
	const struct rcconf_edit *edit,
	struct rcconf_model *model)
{
	char value[RCCONF_SETTING_VALUE_CAPACITY];
	int enabled;
	int difference;
	int error;

	/* A new value is read with the defaults under it, as every reader does. */
	if (edit->setting != NULL && edit->value != NULL) {
		error = rcconf_load_merged(edit->defaults_path, path, model);
	} else {
		error = rcconf_load(path, model);
	}
	if (error != 0)
		return -1;

	/* The enabled state the edit set. */
	if (edit->setting == NULL) {
		error = rcconf_service_enabled(model, edit->service, &enabled);
		if (error != 0 || enabled != edit->enabled) {
			errno = EINVAL;
			return -1;
		}

		return 0;
	}

	/* A removed setting is gone from the file. */
	error = rcconf_setting_get(model, edit->service, edit->setting, value, sizeof(value));
	if (edit->value == NULL) {
		if (error == 0) {
			errno = EINVAL;
			return -1;
		}

		return 0;
	}

	/* The value the edit set. */
	if (error != 0) {
		errno = EINVAL;
		return -1;
	}
	difference = strcmp(value, edit->value);
	if (difference != 0) {
		errno = EINVAL;
		return -1;
	}

	/* Succeeded: the file says what was meant. */
	return 0;
}
