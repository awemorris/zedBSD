/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ways to open a type of file, shared by the desktop applications: what
 * the lists and the built-in table offer, and the way the user chose
 * (open-with.c).
 */

#ifndef KEILAND_OPEN_WITH_H
#define KEILAND_OPEN_WITH_H

/* The longest name and command of a way, and how many ways a type is offered. */
#define OW_NAME			64
#define OW_COMMAND		512
#define OW_WAYS			8

/* What starts the command of a way that runs in a new terminal window. */
#define OW_TERMINAL_WORD	"@terminal "

/*
 * One way to open a type of file: the name a window shows ("Terminal
 * (less)") and the command, where %f stands for the file's path.  A command
 * that starts with "@terminal " runs the rest in a new terminal window, and
 * "@quicklook" shows the file in Quick Look, and "@extract" has Files
 * extract an archive.
 */
struct ow_way {
	char name[OW_NAME];
	char command[OW_COMMAND];
};

/* Fills the ways the lists and the built-in table offer for a type (the user's choice is not among them unless a list has it); returns the count. */
int ow_offers(const char *type, struct ow_way *ways, int capacity);

/* Reads the user's choice; 0, or an errno value when there is none. */
int ow_choice(const char *type, struct ow_way *way);

/* Sets the choice (NULL: back to the system's default); 0 or an errno value. */
int ow_choose(const char *type, const struct ow_way *way);

/* Adds a way unless its name is there or the list is full. */
void ow_add(struct ow_way *ways, int capacity, int *count, const char *name, const char *command);

#endif
