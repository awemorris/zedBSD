/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements shared userland service service command support.
 */

#include "userland/base/service/service-command.h"

#include "userland/base/service/rcconf.h"
#include "userland/base/service/service-config.h"
#include "userland/base/service/service-option.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SERVICE_PATH_CAPACITY 4096U
#define SERVICE_COMMAND_CAPACITY 256U
#define SERVICE_ARGUMENTS_CAPACITY 512U
#define SERVICE_TYPE_CAPACITY 16U
#define SERVICE_RESTART_CAPACITY 16U

/* The most rows of an option listing: the declared options and the settings that are none. */
#define OPTION_ROW_MAX (2 * RCCONF_SETTING_MAX)

/* A value as a listing shows it, which may be quoted. */
#define OPTION_SHOWN_CAPACITY (RCCONF_SETTING_VALUE_CAPACITY + 2)

enum service_operation {
	SERVICE_OPERATION_LIST,
	SERVICE_OPERATION_SHOW,
	SERVICE_OPERATION_START,
	SERVICE_OPERATION_STOP,
	SERVICE_OPERATION_RESTART,
	SERVICE_OPERATION_ENABLE,
	SERVICE_OPERATION_DISABLE,
	SERVICE_OPERATION_RELOAD,
};

struct service_command {
	enum service_operation operation;
	char name[ZSV1_NAME_CAPACITY];
};

struct service_metadata {
	char type[SERVICE_TYPE_CAPACITY];
	char command[SERVICE_COMMAND_CAPACITY];
	char arguments[SERVICE_ARGUMENTS_CAPACITY];
	char restart[SERVICE_RESTART_CAPACITY];
};

struct service_command_result {
	struct zsv1_response response;
	struct service_metadata metadata;
};

enum option_action {
	OPTION_LIST,
	OPTION_SET,
	OPTION_UNSET,
};

/* What one "option" command asks of the files. */
struct option_command {
	enum option_action action;
	const char *service;
	const char *option;
	char *const *words;		/* the words of a value to set */
	int word_count;
};

/* One line of an option listing. */
struct option_row {
	const char *name;
	const char *from;
	const char *description;
	char value[OPTION_SHOWN_CAPACITY];
};

/*
 * Everything a listing reads, held on the heap: the two views of the
 * configuration are too large for the stack.
 */
struct option_listing {
	struct service_option options[RCCONF_SETTING_MAX];
	struct option_row rows[OPTION_ROW_MAX];
	struct rcconf_model machine;	/* /etc/rc.conf alone */
	struct rcconf_model merged;	/* over the defaults */
};

static int context_valid(const struct service_command_context *context);
static int parse_command(int argc, char *const argv[], struct service_command *command, FILE *error);
static int request_init(struct service_command_context *context, enum zsv1_command command, const char *name, struct zsv1_response *response, int policy_changed);
static int call_init(struct service_command_context *context, const struct zsv1_request *request, struct zsv1_response *response, int policy_changed);
static int response_bounds_valid(const struct zsv1_response *response);
static int response_has_error(const struct zsv1_response *response);
static int print_list(struct service_command_context *context, const struct zsv1_response *response);
static int service_record_valid(const struct zsv1_service_record *service);
static int print_table_header(FILE *output);
static int print_service(FILE *output, const struct zsv1_service_record *service);
static int load_metadata(const struct service_command_context *context, const char *name, struct service_metadata *metadata);
static int optional_assignment(const char *path, const char *key, char *output, size_t capacity);
static int print_detail(struct service_command_context *context, const char *name, struct service_command_result *result);
static int print_dependency(FILE *output, const char *label, const struct zsv1_dependency_record *dependencies, size_t count, enum zsv1_dependency_type type);
static int run_option(struct service_command_context *context, int argc, char *const argv[]);
static int parse_option_command(int argc, char *const argv[], struct option_command *command, FILE *error);
static int list_options(struct service_command_context *context, const struct option_command *command, const char *definition);
static size_t collect_rows(struct option_listing *listing, size_t declared, const char *service);
static void shown_value(const struct service_option *option, const char *stored, char *shown, size_t capacity);
static int print_rows(FILE *output, const struct option_row *rows, size_t count);
static int set_option(struct service_command_context *context, const struct option_command *command, const char *definition);
static int unset_option(struct service_command_context *context, const struct option_command *command, const char *definition);
static int join_words(char *const words[], int count, char *value, size_t capacity);
static int print_change(struct service_command_context *context, const char *verb, const struct option_command *command, const char *shown, int takes_effect);
static int run_policy(struct service_command_context *context, const struct service_command *command);
static int response_is_ok(const struct zsv1_response *response, const char *token);
static int run_runtime(struct service_command_context *context, const struct service_command *command);
static const char *expected_ok(enum service_operation operation);
static enum zsv1_command runtime_command(enum service_operation operation);
static int default_zsv1_call(void *opaque, const char *path, const struct zsv1_request *request, struct zsv1_response *response);
static int service_record_compare(const void *left, const void *right);
static int dependency_record_compare(const void *left, const void *right);

/*
 * Implements the service command context init operation.
 */
void
service_command_context_init(
	struct service_command_context *context)
{
	/* Handles the context availability. */
	if (context == NULL)
		return;
	memset(context, 0, sizeof(*context));
	context->rcconf_path = RCCONF_PATH;
	context->rcconf_defaults_path = RCCONF_DEFAULTS_PATH;
	context->service_directory = SERVICE_DEFINITION_DIRECTORY;
	context->init_socket = ZSV1_INIT_SOCKET;
	context->effective_uid = geteuid();
	context->output = stdout;
	context->error = stderr;
	context->zsv1_call = default_zsv1_call;
}

/*
 * Implements the service command print usage operation.
 */
void
service_command_print_usage(
	FILE *stream)
{
	/* Handles the stream availability. */
	if (stream == NULL)
		return;
	(void)fprintf(stream, "usage: service list\n"
			      "       service show [name]\n"
			      "       service status name\n"
			      "       service start name\n"
			      "       service stop name\n"
			      "       service restart name\n"
			      "       service enable name\n"
			      "       service disable name\n"
			      "       service reload\n"
			      "       service option name [list]\n"
			      "       service option name set option value...\n"
			      "       service option name unset option\n");
}

/*
 * Implements the service command dispatch operation.
 */
int
service_command_dispatch(
	struct service_command_context *context,
	int argc,
	char *const argv[])
{
	int function_result;
	int difference;
	struct service_command command;
	struct service_command_result result;

	/* Handles a failed context valid operation. */
	if (!context_valid(context)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return 1;
	}

	/* The options of a service are in the files alone: init is asked nothing. */
	difference = 1;
	if (argc >= 1 && argv != NULL)
		difference = strcmp(argv[0], "option");
	if (difference == 0) {
		function_result = run_option(context, argc, argv);
		return function_result;
	}

	/* Validates the command-line arguments. */
	if (parse_command(argc, argv, &command, context->error) != 0)
		return 2;

	/* Handles the context condition. */
	if (context->effective_uid != 0) {
		(void)fprintf(context->error,
			      "service: effective UID 0 is required\n");

		/* Reports operation failure. */
		return 1;
	}

	/* Handles the command condition. */
	if (command.operation == SERVICE_OPERATION_LIST) {
		/* Handles a failed request init operation. */
		if (request_init(context, ZSV1_COMMAND_LIST, NULL,
				 &result.response, 0) != 0)

			/* Reports operation failure. */
			return 1;

		/* Computes the function result. */
		function_result = print_list(context, &result.response) == 0 ? 0 : 1;

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles the command condition. */
	if (command.operation == SERVICE_OPERATION_SHOW) {
		/* Handles a failed request init operation. */
		if (request_init(context, ZSV1_COMMAND_SHOW, command.name,
				 &result.response, 0) != 0)

			/* Reports operation failure. */
			return 1;

		/* Handles a failed load metadata operation. */
		if (load_metadata(context, command.name, &result.metadata) !=
		    0) {
			(void)fprintf(context->error,
				      "service: invalid or missing definition "
				      "for %s: %s\n",
				      command.name, strerror(errno));

			/* Reports operation failure. */
			return 1;
		}

		/* Computes the function result. */
		function_result = print_detail(context, command.name, &result) == 0 ? 0
									 : 1;

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles the command condition. */
	if (command.operation == SERVICE_OPERATION_ENABLE ||
	    command.operation == SERVICE_OPERATION_DISABLE) {
		/* Obtains the run policy result. */
		function_result = run_policy(context, &command);

		/* Returns the computed result. */
		return function_result;
	}

	/* Obtains the run runtime result. */
	function_result = run_runtime(context, &command);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the context valid operation. */
static int
context_valid(
	const struct service_command_context *context)
{
	/* Returns the computed result. */
	return context != NULL && context->rcconf_path != NULL &&
	       context->rcconf_defaults_path != NULL &&
	       context->service_directory != NULL &&
	       context->init_socket != NULL && context->output != NULL &&
	       context->error != NULL && context->zsv1_call != NULL;
}

/* Supports the parse command operation. */
static int
parse_command(
	int argc,
	char *const argv[],
	struct service_command *command,
	FILE *error)
{
	const char *verb;
	int needs_name;

	needs_name = 0;

	/* Validates the command-line arguments. */
	if (argc < 1 || argv == NULL || command == NULL) {
		service_command_print_usage(error);

		/* Reports operation failure. */
		return -1;
	}
	memset(command, 0, sizeof(*command));
	verb = argv[0];

	/* Selects the matching value. */
	if (strcmp(verb, "list") == 0) {
		command->operation = SERVICE_OPERATION_LIST;

		/* Validates the command-line arguments. */
		if (argc != 1)
			goto arity;
	} else if (strcmp(verb, "show") == 0) {
		/* Validates the command-line arguments. */
		if (argc == 1)
			command->operation = SERVICE_OPERATION_LIST;
		else if (argc == 2) {
			command->operation = SERVICE_OPERATION_SHOW;
			needs_name = 1;
		} else {
			goto arity;
		}
	} else if (strcmp(verb, "status") == 0) {
		command->operation = SERVICE_OPERATION_SHOW;
		needs_name = 1;

		/* Validates the command-line arguments. */
		if (argc != 2)
			goto arity;
	} else if (strcmp(verb, "start") == 0) {
		command->operation = SERVICE_OPERATION_START;
		needs_name = 1;

		/* Validates the command-line arguments. */
		if (argc != 2)
			goto arity;
	} else if (strcmp(verb, "stop") == 0) {
		command->operation = SERVICE_OPERATION_STOP;
		needs_name = 1;

		/* Validates the command-line arguments. */
		if (argc != 2)
			goto arity;
	} else if (strcmp(verb, "restart") == 0) {
		command->operation = SERVICE_OPERATION_RESTART;
		needs_name = 1;

		/* Validates the command-line arguments. */
		if (argc != 2)
			goto arity;
	} else if (strcmp(verb, "enable") == 0) {
		command->operation = SERVICE_OPERATION_ENABLE;
		needs_name = 1;

		/* Validates the command-line arguments. */
		if (argc != 2)
			goto arity;
	} else if (strcmp(verb, "disable") == 0) {
		command->operation = SERVICE_OPERATION_DISABLE;
		needs_name = 1;

		/* Validates the command-line arguments. */
		if (argc != 2)
			goto arity;
	} else if (strcmp(verb, "reload") == 0) {
		command->operation = SERVICE_OPERATION_RELOAD;

		/* Validates the command-line arguments. */
		if (argc != 1)
			goto arity;
	} else {
		(void)fprintf(error, "service: unknown command: %s\n", verb);
		service_command_print_usage(error);

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the name condition. */
	if (needs_name) {
		/* Validates the command-line arguments. */
		if (!zsv1_name_valid(argv[1])) {
			(void)fprintf(error,
				      "service: invalid service name: %s\n",
				      argv[1]);

			/* Reports operation failure. */
			return -1;
		}
		strcpy(command->name, argv[1]);
	}

	/* Reports successful completion. */
	return 0;

arity:
	(void)fprintf(error, "service: invalid arguments for %s\n", verb);
	service_command_print_usage(error);

	/* Reports operation failure. */
	return -1;
}

/* Supports the request init operation. */
static int
request_init(
	struct service_command_context *context,
	enum zsv1_command command,
	const char *name,
	struct zsv1_response *response,
	int policy_changed)
{
	int function_result;
	struct zsv1_request request;

	memset(&request, 0, sizeof(request));
	request.command = command;

	/* Handles the name availability. */
	if (name != NULL)
		strcpy(request.service, name);
	memset(response, 0, sizeof(*response));

	/* Obtains the call init result. */
	function_result = call_init(context, &request, response, policy_changed);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the call init operation. */
static int
call_init(
	struct service_command_context *context,
	const struct zsv1_request *request,
	struct zsv1_response *response,
	int policy_changed)
{
	/* Handles a failed zsv1 call operation. */
	if (context->zsv1_call(context->zsv1_opaque, context->init_socket,
			       request, response) != 0) {
		/* Handles the policy changed condition. */
		if (policy_changed) {
			(void)fprintf(
			    context->error,
			    "service: persistent policy changed; init "
			    "reload failed: %s; runtime policy may "
			    "remain stale\n",
			    strerror(errno));
		} else {
			(void)fprintf(context->error,
				      "service: init request failed: %s\n",
				      strerror(errno));
		}

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed response bounds valid operation. */
	if (!response->ended || !response_bounds_valid(response)) {
		/* Handles the policy changed condition. */
		if (policy_changed) {
			(void)fprintf(
			    context->error,
			    "service: persistent policy changed; init "
			    "reload returned an invalid ZSV1 response; "
			    "runtime policy may remain stale\n");
		} else {
			(void)fprintf(context->error,
				      "service: invalid ZSV1 response\n");
		}

		/* Reports operation failure. */
		return -1;
	}

	/* Handles an operation failure. */
	if (response->error_present) {
		/* Handles an operation failure. */
		if (!response_has_error(response)) {
			/* Handles the policy changed condition. */
			if (policy_changed) {
				(void)fprintf(
				    context->error,
				    "service: persistent policy changed; init "
				    "reload returned an invalid ZSV1 response; "
				    "runtime policy may remain stale\n");
			} else {
				(void)fprintf(
				    context->error,
				    "service: invalid ZSV1 response\n");
			}

			/* Reports operation failure. */
			return -1;
		}

		/* Handles the policy changed condition. */
		if (policy_changed) {
			(void)fprintf(
			    context->error,
			    "service: persistent policy changed; init "
			    "reload failed: %s (errno %d); runtime "
			    "policy may remain stale\n",
			    response->error_reason, response->error_number);
		} else {
			(void)fprintf(context->error,
				      "service: init rejected request: %s "
				      "(errno %d)\n",
				      response->error_reason,
				      response->error_number);
		}

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the response bounds valid operation. */
static int
response_bounds_valid(
	const struct zsv1_response *response)
{
	int function_result;

	/* Computes the function result. */
	function_result = response->service_count <= ZSV1_SERVICE_MAX &&
	       response->dependency_count <= ZSV1_DEPENDENCY_MAX &&
	       (!response->ok_present ||
		memchr(response->ok_token, '\0', sizeof(response->ok_token)) !=
		    NULL) &&
	       (!response->error_present ||
		memchr(response->error_reason, '\0',
		       sizeof(response->error_reason)) != NULL);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the response has error operation. */
static int
response_has_error(
	const struct zsv1_response *response)
{
	/* Returns the computed result. */
	return response->error_present && !response->ok_present &&
	       response->service_count == 0 && response->dependency_count == 0;
}

/* Supports the print list operation. */
static int
print_list(
	struct service_command_context *context,
	const struct zsv1_response *response)
{
	struct zsv1_service_record services[ZSV1_SERVICE_MAX];
	size_t index;

	/* Handles the response condition. */
	if (response->ok_present || response->dependency_count != 0)
		goto invalid;
	memcpy(services, response->services,
	       response->service_count * sizeof(services[0]));

	/* Process each remaining element. */
	for (index = 0; index < response->service_count; index++) {
		/* Handles a failed service record valid operation. */
		if (!service_record_valid(&services[index]))
			goto invalid;
	}
	qsort(services, response->service_count, sizeof(services[0]),
	      service_record_compare);

	/* Handles a failed print table header operation. */
	if (print_table_header(context->output) != 0)
		return -1;

	/* Process each remaining element. */
	for (index = 0; index < response->service_count; index++) {
		/* Handles a failed print service operation. */
		if (print_service(context->output, &services[index]) != 0)
			return -1;
	}

	/* Reports successful completion. */
	return 0;

invalid:
	(void)fprintf(context->error, "service: invalid ZSV1 LIST response\n");

	/* Reports operation failure. */
	return -1;
}

/* Supports the service record valid operation. */
static int
service_record_valid(
	const struct zsv1_service_record *service)
{
	int function_result;

	/* Computes the function result. */
	function_result = service != NULL &&
	       memchr(service->name, '\0', sizeof(service->name)) != NULL &&
	       zsv1_name_valid(service->name) &&
	       zsv1_state_name(service->state) != NULL &&
	       (service->enabled == 0 || service->enabled == 1) &&
	       service->pid >= 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the print table header operation. */
static int
print_table_header(
	FILE *output)
{
	int function_result;

	/* Computes the function result. */
	function_result = fprintf(output, "%-11s %-9s %-9s %s\n", "NAME", "STATUS",
		       "ENABLED", "PID") < 0
		   ? -1
		   : 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the print service operation. */
static int
print_service(
	FILE *output,
	const struct zsv1_service_record *service)
{
	int function_result;
	const char *state;

	state = zsv1_state_name(service->state);

	/* Handles the state availability. */
	if (state == NULL)
		return -1;

	/* Handles the service condition. */
	if (service->pid > 0) {
		/* Computes the function result. */
		function_result = fprintf(output, "%-11s %-9s %-9s %ld\n", service->name,
			       state, service->enabled ? "yes" : "no",
			       (long)service->pid) < 0
			   ? -1
			   : 0;

		/* Returns the computed result. */
		return function_result;
	}

	/* Computes the function result. */
	function_result = fprintf(output, "%-11s %-9s %-9s -\n", service->name, state,
		       service->enabled ? "yes" : "no") < 0
		   ? -1
		   : 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the load metadata operation. */
static int
load_metadata(
	const struct service_command_context *context,
	const char *name,
	struct service_metadata *metadata)
{
	char path[SERVICE_PATH_CAPACITY], value[SERVICE_TYPE_CAPACITY];
	int result;

	/* Handles a failed snprintf operation. */
	if (snprintf(path, sizeof(path), "%s/%s", context->service_directory,
		     name) >= (int)sizeof(path)) {
		errno = ENAMETOOLONG;

		/* Reports operation failure. */
		return -1;
	}
	memset(metadata, 0, sizeof(*metadata));

	/* Handles a failed assignment get operation. */
	if (assignment_get(path, "command", metadata->command,
			   sizeof(metadata->command)) != 0)

		/* Reports operation failure. */
		return -1;

	/* Handles the metadata condition. */
	if (metadata->command[0] != '/') {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed optional assignment operation. */
	if (optional_assignment(path, "arguments", metadata->arguments,
				sizeof(metadata->arguments)) < 0)

		/* Reports operation failure. */
		return -1;
	strcpy(metadata->type, "daemon");
	result = optional_assignment(path, "type", value, sizeof(value));

	/* Checks the operation result. */
	if (result < 0)
		return -1;

	/* Checks the operation result. */
	if (result > 0) {
		/* Selects the matching value. */
		if (strcmp(value, "daemon") != 0 &&
		    strcmp(value, "oneshot") != 0 &&
		    strcmp(value, "respawn") != 0) {
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}
		strcpy(metadata->type, value);
	}
	strcpy(metadata->restart, "no");
	result = optional_assignment(path, "restart", value, sizeof(value));

	/* Checks the operation result. */
	if (result < 0)
		return -1;

	/* Checks the operation result. */
	if (result > 0) {
		/* Handles an operation failure. */
		if (strcmp(value, "no") != 0 && strcmp(value, "always") != 0 &&
		    strcmp(value, "on-failure") != 0) {
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}
		strcpy(metadata->restart, value);
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the optional assignment operation. */
static int
optional_assignment(
	const char *path,
	const char *key,
	char *output,
	size_t capacity)
{
	/* Handles a failed assignment get operation. */
	if (assignment_get(path, key, output, capacity) == 0)
		return 1;

	/* Handles the reported system error. */
	if (errno == ENOENT) {
		output[0] = '\0';

		/* Reports successful completion. */
		return 0;
	}

	/* Reports operation failure. */
	return -1;
}

/* Supports the print detail operation. */
static int
print_detail(
	struct service_command_context *context,
	const char *name,
	struct service_command_result *result)
{
	struct zsv1_response *response;
	struct zsv1_dependency_record dependencies[ZSV1_DEPENDENCY_MAX];
	const struct zsv1_service_record *service;
	size_t index;

	response = &result->response;

	/* Handles a failed service record valid operation. */
	if (response->ok_present || response->service_count != 1 ||
	    !service_record_valid(&response->services[0]) ||
	    strcmp(response->services[0].name, name) != 0)
		goto invalid;
	service = &response->services[0];
	memcpy(dependencies, response->dependencies,
	       response->dependency_count * sizeof(dependencies[0]));

	/* Process each remaining element. */
	for (index = 0; index < response->dependency_count; index++) {
		/* Handles a failed memchr operation. */
		if (memchr(dependencies[index].name, '\0',
			   sizeof(dependencies[index].name)) == NULL ||
		    (dependencies[index].type != ZSV1_DEPENDENCY_AFTER &&
		     dependencies[index].type != ZSV1_DEPENDENCY_REQUIRES) ||
		    !zsv1_name_valid(dependencies[index].name))
			goto invalid;
	}
	qsort(dependencies, response->dependency_count, sizeof(dependencies[0]),
	      dependency_record_compare);

	/* Handles a failed print table header operation. */
	if (print_table_header(context->output) != 0 ||
	    print_service(context->output, service) != 0 ||
	    fprintf(context->output, "\n%-12s%s\n%-12s%s%s%s\n%-12s%s\n",
		    "TYPE", result->metadata.type, "COMMAND",
		    result->metadata.command,
		    result->metadata.arguments[0] != '\0' ? " " : "",
		    result->metadata.arguments, "RESTART",
		    result->metadata.restart) < 0 ||
	    print_dependency(context->output, "AFTER", dependencies,
			     response->dependency_count,
			     ZSV1_DEPENDENCY_AFTER) != 0 ||
	    print_dependency(context->output, "REQUIRES", dependencies,
			     response->dependency_count,
			     ZSV1_DEPENDENCY_REQUIRES) != 0)

		/* Reports operation failure. */
		return -1;

	/* Reports successful completion. */
	return 0;

invalid:
	(void)fprintf(context->error, "service: invalid ZSV1 SHOW response\n");

	/* Reports operation failure. */
	return -1;
}

/* Supports the print dependency operation. */
static int
print_dependency(
	FILE *output,
	const char *label,
	const struct zsv1_dependency_record *dependencies,
	size_t count,
	enum zsv1_dependency_type type)
{
	int function_result;
	size_t index;
	int first;

	first = 1;

	/* Handles a failed fprintf operation. */
	if (fprintf(output, "%-12s", label) < 0)
		return -1;

	/* Process each remaining element. */
	for (index = 0; index < count; index++) {
		/* Handles the dependencies condition. */
		if (dependencies[index].type != type)
			continue;

		/* Handles a failed fprintf operation. */
		if (fprintf(output, "%s%s", first ? "" : ",",
			    dependencies[index].name) < 0)

			/* Reports operation failure. */
			return -1;
		first = 0;
	}

	/* Computes the function result. */
	function_result = fprintf(output, "%s\n", first ? "-" : "") < 0 ? -1 : 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the run policy operation. */
static int
run_policy(
	struct service_command_context *context,
	const struct service_command *command)
{
	int function_result;
	struct service_command_result result;
	struct zsv1_response reload_response;
	int enabled = command->operation == SERVICE_OPERATION_ENABLE;

	/* Handles a failed load metadata operation. */
	if (load_metadata(context, command->name, &result.metadata) != 0) {
		(void)fprintf(
		    context->error,
		    "service: invalid or missing definition for %s: %s\n",
		    command->name, strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* Handles a failed request init operation. */
	if (request_init(context, ZSV1_COMMAND_SHOW, command->name,
			 &result.response, 0) != 0)

		/* Reports operation failure. */
		return 1;

	/* Handles a failed service record valid operation. */
	if (result.response.ok_present || result.response.service_count != 1 ||
	    !service_record_valid(&result.response.services[0]) ||
	    strcmp(result.response.services[0].name, command->name) != 0) {
		(void)fprintf(context->error,
			      "service: invalid ZSV1 SHOW response\n");

		/* Reports operation failure. */
		return 1;
	}

	/* Handles a failed rcconf set enabled operation. */
	if (rcconf_set_enabled(context->rcconf_path, command->name, enabled) !=
	    0) {
		(void)fprintf(context->error, "service: cannot update %s: %s\n",
			      context->rcconf_path, strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* Handles a failed request init operation. */
	if (request_init(context, ZSV1_COMMAND_RELOAD, NULL, &reload_response,
			 1) != 0)

		/* Reports operation failure. */
		return 1;

	/* Handles a failed response is ok operation. */
	if (!response_is_ok(&reload_response, "reloaded")) {
		(void)fprintf(
		    context->error,
		    "service: persistent policy changed; init reload "
		    "returned an invalid ZSV1 response; runtime policy "
		    "may remain stale\n");

		/* Reports operation failure. */
		return 1;
	}

	/* Computes the function result. */
	function_result = fprintf(context->output, "OK %s %s\n",
		       enabled ? "enabled" : "disabled", command->name) < 0
		   ? 1
		   : 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the response is ok operation. */
static int
response_is_ok(
	const struct zsv1_response *response,
	const char *token)
{
	int function_result;

	/* Computes the function result. */
	function_result = response->ended && !response->error_present &&
	       response->ok_present && strcmp(response->ok_token, token) == 0 &&
	       response->service_count == 0 && response->dependency_count == 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the run runtime operation. */
static int
run_runtime(
	struct service_command_context *context,
	const struct service_command *command)
{
	int function_result;
	struct zsv1_response response;
	const char *token;
	const char *name = command->name[0] != '\0' ? command->name : NULL;

	token = expected_ok(command->operation);

	/* Handles a failed request init operation. */
	if (request_init(context, runtime_command(command->operation), name,
			 &response, 0) != 0)

		/* Reports operation failure. */
		return 1;

	/* Handles a failed response is ok operation. */
	if (token == NULL || !response_is_ok(&response, token)) {
		(void)fprintf(context->error,
			      "service: invalid ZSV1 response\n");

		/* Reports operation failure. */
		return 1;
	}

	/* Handles the command condition. */
	if (command->operation == SERVICE_OPERATION_RELOAD) {
		/* Computes the function result. */
		function_result = fprintf(context->output, "OK reloaded\n") < 0 ? 1 : 0;

		/* Returns the computed result. */
		return function_result;
	}

	/* Computes the function result. */
	function_result = fprintf(context->output, "OK %s\n", token) < 0 ? 1 : 0;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Lists, sets or unsets the options of a service.  Reading needs no
 * privilege; a change is made to /etc/rc.conf by the superuser alone.
 */
static int
run_option(
	struct service_command_context *context,
	int argc,
	char *const argv[])
{
	struct option_command command;
	struct service_metadata metadata;
	char definition[SERVICE_PATH_CAPACITY];
	int length;
	int status;

	/* The command's words. */
	status = parse_option_command(argc, argv, &command, context->error);
	if (status != 0)
		return 2;

	/* Only the superuser changes a setting. */
	if (command.action != OPTION_LIST && context->effective_uid != 0) {
		(void)fprintf(context->error, "service: effective UID 0 is required\n");
		return 1;
	}

	/* The service must have a definition that init would take. */
	status = load_metadata(context, command.service, &metadata);
	if (status != 0) {
		(void)fprintf(context->error, "service: invalid or missing definition for %s: %s\n", command.service, strerror(errno));
		return 1;
	}

	/* The definition, which declares the options. */
	length = snprintf(definition, sizeof(definition), "%s/%s", context->service_directory, command.service);
	if (length < 0 || (size_t)length >= sizeof(definition)) {
		(void)fprintf(context->error, "service: invalid or missing definition for %s: %s\n", command.service, strerror(ENAMETOOLONG));
		return 1;
	}

	/* Does what was asked. */
	switch (command.action) {
	case OPTION_SET:
		status = set_option(context, &command, definition);
		break;
	case OPTION_UNSET:
		status = unset_option(context, &command, definition);
		break;
	default:
		status = list_options(context, &command, definition);
		break;
	}

	/* The exit status of the operation. */
	return status;
}

/* Reads "option NAME [list]", "option NAME set OPTION VALUE..." or "option NAME unset OPTION". */
static int
parse_option_command(
	int argc,
	char *const argv[],
	struct option_command *command,
	FILE *error)
{
	const char *verb;
	int named;
	int set;
	int unset;
	int list;

	memset(command, 0, sizeof(*command));

	/* A service is always named. */
	if (argc < 2)
		goto arity;
	named = zsv1_name_valid(argv[1]);
	if (!named) {
		(void)fprintf(error, "service: invalid service name: %s\n", argv[1]);
		return -1;
	}
	command->service = argv[1];

	/* A name alone lists. */
	if (argc == 2)
		return 0;
	verb = argv[2];
	list = strcmp(verb, "list");
	set = strcmp(verb, "set");
	unset = strcmp(verb, "unset");

	/* The verb and the words it takes. */
	if (list == 0) {
		if (argc != 3)
			goto arity;
		return 0;
	} else if (set == 0) {
		if (argc < 5)
			goto arity;
		command->action = OPTION_SET;
		command->words = &argv[4];
		command->word_count = argc - 4;
	} else if (unset == 0) {
		if (argc != 4)
			goto arity;
		command->action = OPTION_UNSET;
	} else {
		(void)fprintf(error, "service: unknown command: option %s\n", verb);
		service_command_print_usage(error);
		return -1;
	}

	/* The option is named in the form a setting has. */
	named = service_name_valid(argv[3]);
	if (!named) {
		(void)fprintf(error, "service: invalid option name: %s\n", argv[3]);
		return -1;
	}
	command->option = argv[3];

	/* Succeeded: the command is complete. */
	return 0;

arity:
	(void)fprintf(error, "service: invalid arguments for option\n");
	service_command_print_usage(error);
	return -1;
}

/* Prints each declared option with its value and where the value comes from. */
static int
list_options(
	struct service_command_context *context,
	const struct option_command *command,
	const char *definition)
{
	struct option_listing *listing;
	size_t declared;
	size_t count;
	int status;

	/* The options, and the configuration as /etc/rc.conf and the defaults have it. */
	listing = malloc(sizeof(*listing));
	if (listing == NULL) {
		(void)fprintf(context->error, "service: cannot read %s: %s\n", context->rcconf_path, strerror(errno));
		return 1;
	}
	status = service_option_list(definition, listing->options, RCCONF_SETTING_MAX, &declared);
	if (status != 0) {
		(void)fprintf(context->error, "service: invalid or missing definition for %s: %s\n", command->service, strerror(errno));
		free(listing);
		return 1;
	}
	status = rcconf_load(context->rcconf_path, &listing->machine);
	if (status == 0)
		status = rcconf_load_merged(context->rcconf_defaults_path, context->rcconf_path, &listing->merged);
	if (status != 0) {
		(void)fprintf(context->error, "service: cannot read %s: %s\n", context->rcconf_path, strerror(errno));
		free(listing);
		return 1;
	}

	/* One row for each option, then one for each setting that is none. */
	count = collect_rows(listing, declared, command->service);

	/* Prints the table, or that there is nothing to set. */
	if (count == 0) {
		status = fprintf(context->output, "%s has no options\n", command->service);
		if (status < 0)
			status = -1;
		else
			status = 0;
	} else {
		status = print_rows(context->output, listing->rows, count);
	}
	free(listing);
	if (status != 0)
		return 1;

	/* Succeeded: the options are listed. */
	return 0;
}

/*
 * Fills the rows of a listing: the declared options in their order, then the
 * settings of /etc/rc.conf that are no option, which shows a misspelt name.
 */
static size_t
collect_rows(
	struct option_listing *listing,
	size_t declared,
	const char *service)
{
	const struct rcconf_service *machine;
	const struct service_option *option;
	struct option_row *row;
	char stored[RCCONF_SETTING_VALUE_CAPACITY];
	size_t count;
	size_t index;
	size_t other;
	int difference;
	int found;
	int status;

	/* Each declared option, with the machine's value, the defaults' or its own. */
	count = 0;
	for (index = 0; index < declared; index++) {
		option = &listing->options[index];
		row = &listing->rows[count++];
		row->name = option->name;
		row->description = option->description;
		row->from = "set";
		status = rcconf_setting_get(&listing->machine, service, option->name, stored, sizeof(stored));
		if (status != 0) {
			row->from = "default";
			status = rcconf_setting_get(&listing->merged, service, option->name, stored, sizeof(stored));
		}

		/* With no line in either file, the declaration's default holds. */
		if (status != 0) {
			stored[0] = '\0';
			if (option->kind == SERVICE_OPTION_SWITCH) {
				(void)snprintf(stored, sizeof(stored), "off");
				if (option->on)
					(void)snprintf(stored, sizeof(stored), "on");
			}
		}
		shown_value(option, stored, row->value, sizeof(row->value));
	}

	/* The service as /etc/rc.conf alone has it. */
	machine = NULL;
	for (index = 0; index < listing->machine.service_count; index++) {
		difference = strcmp(listing->machine.services[index].name, service);
		if (difference == 0)
			machine = &listing->machine.services[index];
	}
	if (machine == NULL)
		return count;

	/* Its settings that no option declares. */
	for (index = 0; index < machine->setting_count; index++) {
		found = 0;
		for (other = 0; other < declared; other++) {
			difference = strcmp(machine->settings[index].name, listing->options[other].name);
			if (difference == 0)
				found = 1;
		}
		if (found)
			continue;
		row = &listing->rows[count++];
		row->name = machine->settings[index].name;
		row->description = "(not an option of this service)";
		row->from = "set";
		shown_value(NULL, machine->settings[index].value, row->value, sizeof(row->value));
	}

	/* The rows filled. */
	return count;
}

/*
 * Writes a value as a listing shows it: a switch as on or off when it reads as
 * one, and text in double quotes when it is empty or holds a space.  A NULL
 * option is a setting that no option declares.
 */
static void
shown_value(
	const struct service_option *option,
	const char *stored,
	char *shown,
	size_t capacity)
{
	const char *space;
	int status;
	int on;

	/* A switch is shown in one of its two words. */
	if (option != NULL && option->kind == SERVICE_OPTION_SWITCH) {
		status = rcconf_switch_parse(stored, &on);
		if (status == 0) {
			(void)snprintf(shown, capacity, "off");
			if (on)
				(void)snprintf(shown, capacity, "on");
		} else {
			(void)snprintf(shown, capacity, "%s", stored);
		}

		return;
	}

	/* Text that would be lost in the columns is quoted. */
	space = strchr(stored, ' ');
	if (stored[0] == '\0' || space != NULL) {
		(void)snprintf(shown, capacity, "\"%s\"", stored);
		return;
	}
	(void)snprintf(shown, capacity, "%s", stored);
}

/* Prints the listing in columns two spaces apart, each as wide as its longest entry. */
static int
print_rows(
	FILE *output,
	const struct option_row *rows,
	size_t count)
{
	size_t name_width;
	size_t value_width;
	size_t from_width;
	size_t length;
	size_t index;
	int status;

	/* The headings set the least widths. */
	name_width = strlen("OPTION");
	value_width = strlen("VALUE");
	from_width = strlen("FROM");
	for (index = 0; index < count; index++) {
		length = strlen(rows[index].name);
		if (length > name_width)
			name_width = length;
		length = strlen(rows[index].value);
		if (length > value_width)
			value_width = length;
		length = strlen(rows[index].from);
		if (length > from_width)
			from_width = length;
	}

	/* The headings, then the rows. */
	status = fprintf(output, "%-*s  %-*s  %-*s  %s\n", (int)name_width, "OPTION", (int)value_width, "VALUE", (int)from_width, "FROM", "DESCRIPTION");
	if (status < 0)
		return -1;
	for (index = 0; index < count; index++) {
		status = fprintf(output, "%-*s  %-*s  %-*s  %s\n", (int)name_width, rows[index].name, (int)value_width, rows[index].value, (int)from_width, rows[index].from, rows[index].description);
		if (status < 0)
			return -1;
	}

	/* Succeeded: the table is written. */
	return 0;
}

/* Saves a value of a declared option in /etc/rc.conf. */
static int
set_option(
	struct service_command_context *context,
	const struct option_command *command,
	const char *definition)
{
	struct service_option option;
	char value[RCCONF_SETTING_VALUE_CAPACITY];
	char shown[OPTION_SHOWN_CAPACITY];
	int status;
	int on;

	/* Only a declared option is set. */
	status = service_option_find(definition, command->option, &option);
	if (status != 0 && errno == ENOENT) {
		(void)fprintf(context->error, "service: %s has no option %s; \"service option %s list\" shows them\n", command->service, command->option, command->service);
		return 1;
	}
	if (status != 0) {
		(void)fprintf(context->error, "service: invalid or missing definition for %s: %s\n", command->service, strerror(errno));
		return 1;
	}

	/* The words of the value, joined by one space. */
	status = join_words(command->words, command->word_count, value, sizeof(value));
	if (status != 0) {
		(void)fprintf(context->error, "service: %s: the value cannot be written in /etc/rc.conf\n", command->option);
		return 1;
	}

	/* A switch is written in one of its two words. */
	if (option.kind == SERVICE_OPTION_SWITCH) {
		status = rcconf_switch_parse(value, &on);
		if (status != 0) {
			(void)fprintf(context->error, "service: %s is on or off\n", command->option);
			return 1;
		}
		(void)snprintf(value, sizeof(value), "off");
		if (on)
			(void)snprintf(value, sizeof(value), "on");
	}

	/* Writes the line. */
	status = rcconf_set_setting(context->rcconf_defaults_path, context->rcconf_path, command->service, command->option, value);
	if (status != 0 && errno == EILSEQ) {
		(void)fprintf(context->error, "service: %s: the value cannot be written in /etc/rc.conf\n", command->option);
		return 1;
	}
	if (status != 0) {
		(void)fprintf(context->error, "service: cannot update %s: %s\n", context->rcconf_path, strerror(errno));
		return 1;
	}

	/* Says what was saved and when it counts. */
	shown_value(&option, value, shown, sizeof(shown));
	status = print_change(context, "set", command, shown, 1);
	if (status != 0)
		return 1;

	/* Succeeded: the setting is saved. */
	return 0;
}

/*
 * Takes a setting's line out of /etc/rc.conf, which puts the option back to
 * its default.  A setting the definition does not declare can be taken out
 * too, to clear a misspelt name.
 */
static int
unset_option(
	struct service_command_context *context,
	const struct option_command *command,
	const char *definition)
{
	struct service_option option;
	struct rcconf_model *model;
	char value[RCCONF_SETTING_VALUE_CAPACITY];
	int declared;
	int present;
	int status;

	/* Whether the definition declares the option. */
	declared = 1;
	status = service_option_find(definition, command->option, &option);
	if (status != 0 && errno == ENOENT) {
		declared = 0;
	} else if (status != 0) {
		(void)fprintf(context->error, "service: invalid or missing definition for %s: %s\n", command->service, strerror(errno));
		return 1;
	}

	/* Whether /etc/rc.conf has its line. */
	model = malloc(sizeof(*model));
	status = -1;
	if (model != NULL)
		status = rcconf_load(context->rcconf_path, model);
	if (status != 0) {
		(void)fprintf(context->error, "service: cannot update %s: %s\n", context->rcconf_path, strerror(errno));
		free(model);
		return 1;
	}
	present = 0;
	status = rcconf_setting_get(model, command->service, command->option, value, sizeof(value));
	if (status == 0)
		present = 1;
	free(model);

	/* A name that is neither is a mistake. */
	if (!declared && !present) {
		(void)fprintf(context->error, "service: %s has no option %s; \"service option %s list\" shows them\n", command->service, command->option, command->service);
		return 1;
	}

	/* Takes the line out; without one there is nothing to write. */
	if (present) {
		status = rcconf_set_setting(context->rcconf_defaults_path, context->rcconf_path, command->service, command->option, NULL);
		if (status != 0) {
			(void)fprintf(context->error, "service: cannot update %s: %s\n", context->rcconf_path, strerror(errno));
			return 1;
		}
	}
	status = print_change(context, "unset", command, NULL, present);
	if (status != 0)
		return 1;

	/* Succeeded: the option is at its default. */
	return 0;
}

/* Joins the words of a value with one space; fails when they do not fit. */
static int
join_words(
	char *const words[],
	int count,
	char *value,
	size_t capacity)
{
	size_t length;
	size_t space;
	size_t used;
	int index;

	/* Appends word after word, with the space before every one but the first. */
	used = 0;
	value[0] = '\0';
	for (index = 0; index < count; index++) {
		length = strlen(words[index]);
		space = 0;
		if (index != 0)
			space = 1;
		if (used + space + length >= capacity)
			return -1;
		if (space != 0)
			value[used++] = ' ';
		memcpy(value + used, words[index], length + 1U);
		used += length;
	}

	/* Succeeded: value holds the words. */
	return 0;
}

/* Says what was changed, and that a running service takes it at its next start. */
static int
print_change(
	struct service_command_context *context,
	const char *verb,
	const struct option_command *command,
	const char *shown,
	int takes_effect)
{
	int status;

	/* The change, with the value of a setting. */
	if (shown != NULL) {
		status = fprintf(context->output, "OK %s %s %s %s\n", verb, command->service, command->option, shown);
	} else {
		status = fprintf(context->output, "OK %s %s %s\n", verb, command->service, command->option);
	}
	if (status < 0)
		return -1;

	/* When it takes effect. */
	if (takes_effect) {
		status = fprintf(context->output, "It takes effect the next time %s starts; \"service restart %s\" starts it again now.\n", command->service, command->service);
		if (status < 0)
			return -1;
	}

	/* Succeeded: the answer is written. */
	return 0;
}

/* Supports the expected ok operation. */
static const char *
expected_ok(
	enum service_operation operation)
{
	/* Dispatch the selected operation case. */
	switch (operation) {
	case SERVICE_OPERATION_START:
		/* Returns the computed result. */
		return "started";
	case SERVICE_OPERATION_STOP:
		/* Returns the computed result. */
		return "stopped";
	case SERVICE_OPERATION_RESTART:
		/* Returns the computed result. */
		return "restarted";
	case SERVICE_OPERATION_RELOAD:
		/* Returns the computed result. */
		return "reloaded";
	default:
		/* Reports that no result is available. */
		return NULL;
	}
}

/* Supports the runtime command operation. */
static enum zsv1_command
runtime_command(
	enum service_operation operation)
{
	/* Dispatch the selected operation case. */
	switch (operation) {
	case SERVICE_OPERATION_START:
		/* Returns the computed result. */
		return ZSV1_COMMAND_START;
	case SERVICE_OPERATION_STOP:
		/* Returns the computed result. */
		return ZSV1_COMMAND_STOP;
	case SERVICE_OPERATION_RESTART:
		/* Returns the computed result. */
		return ZSV1_COMMAND_RESTART;
	default:
		/* Returns the computed result. */
		return ZSV1_COMMAND_RELOAD;
	}
}

/* Supports the default zsv1 call operation. */
static int
default_zsv1_call(
	void *opaque,
	const char *path,
	const struct zsv1_request *request,
	struct zsv1_response *response)
{
	int function_result;

	(void)opaque;

	/* Obtains the zsv1 client call result. */
	function_result = zsv1_client_call(path, request, response);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the service record compare operation. */
static int
service_record_compare(
	const void *left,
	const void *right)
{
	int function_result;
	const struct zsv1_service_record *a, *b;

	a = left;
	b = right;

	/* Obtains the strcmp result. */
	function_result = strcmp(a->name, b->name);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the dependency record compare operation. */
static int
dependency_record_compare(
	const void *left,
	const void *right)
{
	int function_result;
	const struct zsv1_dependency_record *a, *b;

	a = left;
	b = right;

	/* Handles the a condition. */
	if (a->type != b->type)
		return a->type < b->type ? -1 : 1;

	/* Obtains the strcmp result. */
	function_result = strcmp(a->name, b->name);

	/* Returns the computed result. */
	return function_result;
}
