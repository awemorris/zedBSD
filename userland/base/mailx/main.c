/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mailx utility: sends mail and reads it.
 *
 * With addresses on the command line mailx is in Send Mode: the message is
 * read from standard input and delivered to those addresses, which have to
 * be on this machine.  Without addresses it is in Receive Mode, in which the
 * user reads the mailbox and answers commands.  The mailboxes are written by
 * the delivery helper, mail-deliver; mailx is not set-user-ID itself, because
 * it starts editors and shells.
 *
 * The options -n, -i and -F are accepted in Send Mode as extensions: -n skips
 * the system start-up file, -i ignores interrupts while a message is typed,
 * and -F records the message in a file named after the first recipient.
 */

#include "userland/base/mailx/mailx.h"

#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The usage message, one line for each form of the command. */
#define MX_USAGE \
	"usage: mailx [-E] [-s subject] address...\n" \
	"       mailx -e\n" \
	"       mailx [-HiNn] [-F] [-u user]\n" \
	"       mailx -f [-HiNn] [-F] [file]\n"

/* The letters of the options Receive Mode is told about, in the order main lists them. */
static const char option_letters[] = "efFHiNnu";

static int usage(void);

/*
 * Runs the mailx utility.
 *
 * Gives 0 if the work was done, and a value greater than 0 on a wrong command
 * line or an error.
 */
int
main(
	int argc,
	char **argv)
{
	char receive_options[16];
	const char *subject;
	const char *user;
	size_t option_count;
	int option;
	int discard_empty;
	int test_mail;
	int read_file;
	int header_only;
	int ignore_interrupts;
	int no_initial_summary;
	int no_system_rc;
	int record_by_recipient;
	int send_option;
	int receive_only_option;
	int operands;
	char **operand_list;
	char **receive_argv;
	char *user_argv[2];
	int receive_argc;
	int receive_mode;
	int selected[8];
	size_t index;

	/* Takes the locale the environment names. */
	setlocale(LC_ALL, "");

	/* Reads the options. */
	subject = NULL;
	user = NULL;
	discard_empty = 0;
	test_mail = 0;
	read_file = 0;
	header_only = 0;
	ignore_interrupts = 0;
	no_initial_summary = 0;
	no_system_rc = 0;
	record_by_recipient = 0;
	send_option = 0;
	receive_only_option = 0;
	option = getopt(argc, argv, "EeFHiNnfs:u:");
	while (option != -1) {
		switch (option) {
		case 'E':
			/* Drops a message with an empty body. */
			discard_empty = 1;
			send_option = 1;
			break;

		case 'e':
			/* Tests for mail. */
			test_mail = 1;
			receive_only_option = 1;
			break;

		case 'F':
			/* Records the message in a file named after the first recipient. */
			record_by_recipient = 1;
			break;

		case 'H':
			/* Writes only the header summary. */
			header_only = 1;
			receive_only_option = 1;
			break;

		case 'i':
			/* Ignores interrupts. */
			ignore_interrupts = 1;
			break;

		case 'N':
			/* Writes no initial header summary. */
			no_initial_summary = 1;
			receive_only_option = 1;
			break;

		case 'n':
			/* Skips the system start-up file. */
			no_system_rc = 1;
			break;

		case 'f':
			/* Reads a file instead of the system mailbox. */
			read_file = 1;
			receive_only_option = 1;
			break;

		case 's':
			/* Gives the subject. */
			subject = optarg;
			send_option = 1;
			break;

		case 'u':
			/* Reads the mailbox of a user. */
			user = optarg;
			receive_only_option = 1;
			break;

		default:
			/* An option that does not exist. */
			return usage();
		}

		/* Reads the next option. */
		option = getopt(argc, argv, "EeFHiNnfs:u:");
	}

	/* Takes what follows the options as the operands. */
	operands = argc - optind;
	operand_list = argv + optind;

	/* Chooses the mode: with -f, or with no operands, Receive Mode; with operands, Send Mode. */
	receive_mode = 1;
	if (operands > 0 && !read_file)
		receive_mode = 0;

	/* Refuses -e together with any other option or an operand. */
	if (test_mail && (operands > 0 || send_option || read_file || header_only || no_initial_summary || user != NULL || ignore_interrupts || no_system_rc || record_by_recipient))
		return usage();

	/* Refuses an option of Receive Mode in Send Mode. */
	if (!receive_mode && receive_only_option)
		return usage();

	/* Refuses an option of Send Mode in Receive Mode. */
	if (receive_mode && send_option)
		return usage();

	/* Refuses -f with -u, and -f with more than one file. */
	if (read_file && (user != NULL || operands > 1))
		return usage();

	/* Sets up the variables in the order the manual gives: defaults, options, the environment, start-up files. */
	mx_receive_mode = receive_mode;
	mx_var_defaults();
	if (ignore_interrupts)
		mx_var_set("ignore", NULL);

	/* Marks that the message is to be recorded in a file named after the first recipient. */
	if (record_by_recipient)
		mx_var_set(".F", "");

	/* Takes the variables the environment gives and reads the start-up files. */
	mx_var_import_environment();
	mx_startup(no_system_rc);

	/* Runs Send Mode. */
	if (!receive_mode)
		return mx_send_main(subject, discard_empty, operands, operand_list);

	/* Lists the options Receive Mode is given, as letters. */
	selected[0] = test_mail;
	selected[1] = read_file;
	selected[2] = record_by_recipient;
	selected[3] = header_only;
	selected[4] = ignore_interrupts;
	selected[5] = no_initial_summary;
	selected[6] = no_system_rc;
	selected[7] = (user != NULL);
	option_count = 0;
	for (index = 0;
	     index < 8;
	     index++) {
		if (selected[index]) {
			receive_options[option_count] = option_letters[index];
			option_count++;
		}
	}

	/* Ends the string of letters. */
	receive_options[option_count] = '\0';

	/* Gives Receive Mode the user or the file as its one argument, if there is one. */
	receive_argv = operand_list;
	receive_argc = operands;
	if (user != NULL) {
		user_argv[0] = (char *)user;
		user_argv[1] = NULL;
		receive_argv = user_argv;
		receive_argc = 1;
	}

	/* Runs Receive Mode. */
	return mx_receive_main(receive_argc, receive_argv, receive_options);
}

/* Writes the usage message and gives the exit status for a wrong command line. */
static int
usage(void)
{
	/* Writes the four forms of the command. */
	fputs(MX_USAGE, stderr);

	/* A wrong command line is an error. */
	return 1;
}
