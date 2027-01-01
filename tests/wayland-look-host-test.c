/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the look the command line chooses: the real option
 * parser (main.c) and the rules of the role and the look (role.c), with the
 * rest of the compositor left out.
 *
 * A look is the glass look or the plain one, whether the glass look is drawn
 * solid, and whether the user's setting (desktop.look) is left out of it.
 * No option is glass and follows the setting; --glass, --simple and --solid
 * hold against it, except that --glass and --solid beside --session only say
 * the default; --plain is the plain look; the login screen is always glass;
 * two looks asked for at once are refused.  --single, one window at a time,
 * goes with every look but the plain one, changes no look, and says nothing
 * on the login screen.  The expected values are worked out from these rules,
 * not from the output.
 *
 *   sh tests/wayland-look-host-test.sh OUTDIR
 */

#define main compositor_main
#include "userland/desktop/wayland/main.c"
#undef main

/* One command line, and what the parser must make of it. */
struct look_row {
	const char *name;
	const char *options[4];
	int error;
	unsigned glass;
	unsigned solid;
	unsigned fixed;
	unsigned single;
};

/* One pair of looks that cannot be had together, and the sentence that says why. */
struct refusal_row {
	const char *name;
	struct kwl_look_request request;
	const char *refusal;
};

/* Every command line of the rules: the options in any order end in the same look. */
static const struct look_row look_rows[] = {
	{ "no option", { NULL, NULL, NULL, NULL }, 0, 1U, 0U, 0U, 0U },
	{ "--session", { "--session", NULL, NULL, NULL }, 0, 1U, 0U, 0U, 0U },
	{ "--testing", { "--testing", NULL, NULL, NULL }, 0, 1U, 0U, 0U, 0U },
	{ "--glass", { "--glass", NULL, NULL, NULL }, 0, 1U, 0U, 1U, 0U },
	{ "--simple", { "--simple", NULL, NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--testing --simple", { "--testing", "--simple", NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--session --simple", { "--session", "--simple", NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--simple --session", { "--simple", "--session", NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--solid", { "--solid", NULL, NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--glass --solid", { "--glass", "--solid", NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--solid --glass", { "--solid", "--glass", NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--session --glass", { "--session", "--glass", NULL, NULL }, 0, 1U, 0U, 0U, 0U },
	{ "--glass --session", { "--glass", "--session", NULL, NULL }, 0, 1U, 0U, 0U, 0U },
	{ "--session --solid", { "--session", "--solid", NULL, NULL }, 0, 1U, 1U, 0U, 0U },
	{ "--session --glass --solid", { "--session", "--glass", "--solid", NULL }, 0, 1U, 1U, 0U, 0U },
	{ "--simple --solid", { "--simple", "--solid", NULL, NULL }, 0, 1U, 1U, 1U, 0U },
	{ "--plain", { "--plain", NULL, NULL, NULL }, 0, 0U, 0U, 1U, 0U },
	{ "--greeter", { "--greeter", "--auth-fd=3", NULL, NULL }, 0, 1U, 0U, 1U, 0U },
	{ "--greeter --glass", { "--greeter", "--auth-fd=3", "--glass", NULL }, 0, 1U, 0U, 1U, 0U },
	{ "--greeter --solid", { "--greeter", "--auth-fd=3", "--solid", NULL }, 0, 1U, 0U, 1U, 0U },
	{ "--greeter --simple", { "--greeter", "--auth-fd=3", "--simple", NULL }, 0, 1U, 0U, 1U, 0U },
	{ "--glass --simple", { "--glass", "--simple", NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U },
	{ "--simple --glass", { "--simple", "--glass", NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U },
	{ "--plain --glass", { "--plain", "--glass", NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U },
	{ "--plain --simple", { "--plain", "--simple", NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U },
	{ "--solid --plain", { "--solid", "--plain", NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U },
	{ "--simpl", { "--simpl", NULL, NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U },
	{ "--single", { "--single", NULL, NULL, NULL }, 0, 1U, 0U, 0U, 1U },
	{ "--single --glass", { "--single", "--glass", NULL, NULL }, 0, 1U, 0U, 1U, 1U },
	{ "--simple --single", { "--simple", "--single", NULL, NULL }, 0, 1U, 1U, 1U, 1U },
	{ "--session --single", { "--session", "--single", NULL, NULL }, 0, 1U, 0U, 0U, 1U },
	{ "--testing --single", { "--testing", "--single", NULL, NULL }, 0, 1U, 0U, 0U, 1U },
	{ "--greeter --single", { "--greeter", "--auth-fd=3", "--single", NULL }, 0, 1U, 0U, 1U, 0U },
	{ "--plain --single", { "--plain", "--single", NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U },
	{ "--single --plain", { "--single", "--plain", NULL, NULL }, EINVAL, 0U, 0U, 0U, 0U }
};

/* The refused pairs, asked of the rule itself: the fields are glass, simple, solid, plain, session, greeter, single. */
static const struct refusal_row refusal_rows[] = {
	{ "glass and simple", { 1U, 1U, 0U, 0U, 0U, 0U, 0U }, "--glass and --simple cannot be given together" },
	{ "plain and glass", { 1U, 0U, 0U, 1U, 0U, 0U, 0U }, "--plain cannot be given with --glass, --simple or --solid" },
	{ "plain and simple", { 0U, 1U, 0U, 1U, 0U, 0U, 0U }, "--plain cannot be given with --glass, --simple or --solid" },
	{ "plain and solid", { 0U, 0U, 1U, 1U, 0U, 0U, 0U }, "--plain cannot be given with --glass, --simple or --solid" },
	{ "plain and single", { 0U, 0U, 0U, 1U, 0U, 0U, 1U }, "--plain cannot be given with --single" }
};

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *row, const char *what);
static void case_parse(const struct look_row *row);
static void case_refusal(const struct refusal_row *row);

/*
 * Fake of the test image's screen capture option: it takes none.
 */
int
kwl_shot_option(
	struct kwl_server *server,
	const char *argument)
{
	(void)server;
	(void)argument;
	return 0;
}

/*
 * Fake of the desktop surface's options: it takes none.
 */
int
kwl_desktop_option(
	struct kwl_server *server,
	const char *argument)
{
	(void)server;
	(void)argument;
	return 0;
}

int
main(void)
{
	size_t index;

	/* Reads every command line. */
	for (index = 0; index < sizeof(look_rows) / sizeof(look_rows[0]); index++)
		case_parse(&look_rows[index]);

	/* Asks the rule for the sentence of every refusal. */
	for (index = 0; index < sizeof(refusal_rows) / sizeof(refusal_rows[0]); index++)
		case_refusal(&refusal_rows[index]);

	/* Reports the count of the failures. */
	if (failures != 0U) {
		printf("wayland-look: FAIL %u of %u\n", failures, checks);
		return 1;
	}

	/* Succeeded: every command line ended in the look the rules give. */
	printf("wayland-look: %u checks\n", checks);
	printf("wayland-look: PASS\n");
	return 0;
}

/*
 * Records one check of a row.
 */
static void
check(
	int condition,
	const char *row,
	const char *what)
{
	checks++;
	if (condition)
		return;

	failures++;
	printf("FAIL: %s: %s\n", row, what);
}

/*
 * Parses one command line into a server started from zero and compares the look.
 */
static void
case_parse(
	const struct look_row *row)
{
	static struct kwl_server server;
	char *arguments[6];
	int count;
	int error;

	/* The program's name, then the row's options up to the first one that is not there. */
	arguments[0] = "wayland";
	for (count = 1; count <= 4; count++) {
		if (row->options[count - 1] == NULL)
			break;
		arguments[count] = (char *)row->options[count - 1];
	}
	arguments[count] = NULL;

	/* Parses into a server of nothing but zeroes. */
	memset(&server, 0, sizeof(server));
	error = parse_options(&server, count, arguments);
	check(error == row->error, row->name, "the parser's answer");

	/* A refused command line has no look to compare. */
	if (row->error != 0)
		return;

	/* Compares the look. */
	check(server.glass == row->glass, row->name, "glass");
	check(server.glass_solid == row->solid, row->name, "solid");
	check(server.look_fixed == row->fixed, row->name, "fixed");
	check(server.single == row->single, row->name, "single");
}

/*
 * Asks the rule for one refusal and compares the sentence.
 */
static void
case_refusal(
	const struct refusal_row *row)
{
	struct kwl_look look;
	int error;
	int differs;

	/* Two looks at once are a mistake, which the rule says in words. */
	error = kwl_look_resolve(&row->request, &look);
	check(error == EINVAL, row->name, "refused");
	check(look.refusal != NULL, row->name, "a sentence");
	if (look.refusal == NULL)
		return;

	differs = strcmp(look.refusal, row->refusal);
	check(differs == 0, row->name, "the sentence");
}
