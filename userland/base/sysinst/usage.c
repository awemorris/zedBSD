/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The usage text of sysinst.
 *
 * The command line of every command is checked in main.c and pkgcmd.c; both
 * give the whole text for a command line that is wrong, which exits with 2.
 */

#include "sysinst.h"

#include <stdio.h>

/*
 * The usage, as one text.
 *
 * It is a constant of this file and written out whole, so that the lines
 * of the two kinds of command (those of the base system, those of the
 * packages) stay side by side.
 */
static const char usage_text[] =
	"usage:\n"
	"  sysinst [-r root] [-c conf] list [-u]                   list the base system and the packages; -u asks the repositories first\n"
	"  sysinst update                                          fetch the releases and the INDEX of the packages\n"
	"  sysinst upgrade [-p [version]] [-f] [-n]                upgrade the kernel, the root file system and the packages\n"
	"  sysinst upgrade kernel|rootfs [-p [version]] [-f] [-n]  upgrade one part of the base system\n"
	"  sysinst [-r root] [-c conf] upgrade [-f] name           update a package to the repository's version\n"
	"  sysinst [-r root] [-c conf] upgrade [-f] file.tar.gz    change a package to the version in a file\n"
	"  sysinst [-r root] [-c conf] clean                       remove what was downloaded\n"
	"  sysinst [-r root] [-c conf] install [-f] file.tar.gz    install a package file\n"
	"  sysinst [-r root] [-c conf] install [-f] name ...       install packages from the repository\n"
	"  sysinst [-r root] [-c conf] uninstall [-f] name         remove a package\n"
	"  sysinst [-r root] [-c conf] search term                 search the repository\n"
	"  sysinst [-r root] [-c conf] info [-l] name              show a package or kernel or rootfs (-l: its files)\n"
	"  sysinst [-r root] [-c conf] which path                  name the package that has a file\n"
	"  sysinst [-r root] [-c conf] verify [name]               check installed files against the records\n"
	"  sysinst resume                                          finish an upgrade that was interrupted\n"
	"  sysinst kernel status|previous                          show the kernels, or go back to the previous one\n"
	"  sysinst prune-moved [-b] [-f] [-n] [-q] [-r root]       remove the old copies of files that moved\n"
	"options:\n"
	"  -p  take the newest nightly build (or the release named by version)\n"
	"      for the kernel and the root file system; the option's version follows\n"
	"      it, so name kernel or rootfs before the options\n"
	"  -f  upgrade even when the release installed is the newest, or install\n"
	"      what a refusal would stop\n"
	"  -n  show the plan and change nothing\n"
	"  -u  list: ask the repositories for what is new first\n"
	"  -m  (before the command) write the lines that other programs read\n"
	"exit values: 0 done, 1 failed, 2 wrong command line, 3 done in part\n"
	"(the kernel or the root file system was replaced, a later step failed),\n"
	"4 another sysinst is running\n";

/*
 * Writes the usage to the standard error stream.
 */
void
sysinst_usage(
	void)
{
	/* The text, whole. */
	fputs(usage_text, stderr);
}
