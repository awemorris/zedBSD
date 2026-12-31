/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test program of ssh_client_ask (ssh-client-file.c): asks one secret
 * question on the controlling terminal and prints what came of it, for
 * run-ask.sh to stop, continue and answer.
 *
 * Exit: 0 (answered), 1 (not answered).
 */

#include <stdio.h>
#include <string.h>

#include "ssh-client-common.h"

/* The room for the answer. */
#define TEST_ANSWER_SIZE	256U

/*
 * Asks the question and prints the answer or the error.
 */
int
main(void)
{
	char answer[TEST_ANSWER_SIZE];
	int error;

	/* Asks with the echo off, as a password is asked for. */
	error = ssh_client_ask("Password: ", 0, answer, sizeof(answer));
	if (error != 0) {
		printf("error: %s\n", strerror(error));
		return 1;
	}

	/* Succeeded: shows the answer the test typed. */
	printf("answer: %s\n", answer);
	return 0;
}
