/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The service console for its host test: the real console and commands, run
 * as the superuser would, with an init that only prints the request it is
 * asked and refuses it.
 */

#include "userland/base/service/service-command.h"
#include "userland/base/service/service-console.h"

#include <errno.h>
#include <stdio.h>

static int print_request(void *opaque, const char *path, const struct zsv1_request *request, struct zsv1_response *response);

int
main(
	void)
{
	struct service_command_context context;
	int status;

	/* The console of the superuser, on the standard streams. */
	service_command_context_init(&context);
	context.effective_uid = 0;
	context.zsv1_call = print_request;
	status = service_console_run(&context, stdin);

	/* Tells the test how the console ended. */
	printf("END %d\n", status);
	return status;
}

/* Prints what init is asked, and refuses it. */
static int
print_request(
	void *opaque,
	const char *path,
	const struct zsv1_request *request,
	struct zsv1_response *response)
{
	(void)opaque;
	(void)path;
	(void)response;

	/* The name is what the test looks for. */
	printf("ASKED [%s]\n", request->service);
	errno = ECONNREFUSED;
	return -1;
}
