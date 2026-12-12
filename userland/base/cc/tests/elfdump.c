/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The elfdump tool: an ELF64 dump written from the generic ABI and the
 * three psABIs' relocation tables alone, independently of the tools'
 * own ELF reader, so that the tests of the assembler and the linker check
 * their output against a second reading.  It includes none of the tools'
 * headers and reads every field byte by byte.
 *
 * Usage: elfdump [-h] [-S] [-s] [-r] [-l] [-d] [-x NAME] FILE.  The output
 * has one line per item ("header ...", "section ...", "symbol ...",
 * "reloc ...", "segment ...", "dynamic ...", "hash ...", "hex ...").  The
 * file is untrusted: every offset and size is checked against the file
 * size, and a bad one ends the dump with "elfdump: bad <what>" and status 1.
 */

#include <stdio.h>

/*
 * Dumps the ELF file named on the command line.
 *
 * The dump is not written yet: the tool reports that and ends with the
 * usage-error status.
 */
int
main(
	int argc,
	char **argv)
{
	(void)argc;
	(void)argv;

	/* Reports that the dump is not written yet. */
	fprintf(stderr, "elfdump: not implemented\n");
	return 2;
}
