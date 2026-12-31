/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the options of a service definition.  "options" lists their names,
 * and "option-NAME" gives each one's kind, a switch's default, and what it
 * does.
 */

#include "userland/base/service/service-option.h"

#include "userland/base/service/service-config.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The key that declares one option, before its name. */
#define OPTION_KEY_PREFIX "option-"

/* The longest list of names and the longest declaration of one option. */
#define OPTION_LIST_CAPACITY 512
#define OPTION_DECLARATION_CAPACITY 300

static int read_names(const char *definition, char names[][RCCONF_SETTING_NAME_CAPACITY], size_t *count);
static int add_name(char names[][RCCONF_SETTING_NAME_CAPACITY], size_t *count, const char *name);
static int read_declaration(const char *definition, const char *name, struct service_option *option);
static char *split_word(char *text);

/*
 * Finds one declared option of a definition.
 */
int
service_option_find(
	const char *definition,
	const char *name,
	struct service_option *option)
{
	char names[RCCONF_SETTING_MAX][RCCONF_SETTING_NAME_CAPACITY];
	size_t count;
	size_t index;
	int difference;
	int status;

	/* A lookup needs a definition, a name and somewhere to put the answer. */
	if (definition == NULL || name == NULL || option == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* The names the definition declares. */
	status = read_names(definition, names, &count);
	if (status != 0)
		return -1;

	/* Reads the declaration of the one that is asked for. */
	for (index = 0; index < count; index++) {
		difference = strcmp(names[index], name);
		if (difference != 0)
			continue;
		status = read_declaration(definition, name, option);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The definition does not declare it. */
	errno = ENOENT;
	return -1;
}

/*
 * Reads every declared option of a definition, in the order of its list.
 */
int
service_option_list(
	const char *definition,
	struct service_option *options,
	size_t capacity,
	size_t *count)
{
	char names[RCCONF_SETTING_MAX][RCCONF_SETTING_NAME_CAPACITY];
	size_t declared;
	size_t index;
	int status;

	/* A listing needs a definition and room for the answer. */
	if (definition == NULL || options == NULL || count == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* The names the definition declares. */
	status = read_names(definition, names, &declared);
	if (status != 0)
		return -1;
	if (declared > capacity) {
		errno = EINVAL;
		return -1;
	}

	/* Reads each declaration. */
	for (index = 0; index < declared; index++) {
		status = read_declaration(definition, names[index], &options[index]);
		if (status != 0)
			return -1;
	}
	*count = declared;

	/* Succeeded: options holds every declared one. */
	return 0;
}

/* Reads the names "options" lists; a definition without the key declares none. */
static int
read_names(
	const char *definition,
	char names[][RCCONF_SETTING_NAME_CAPACITY],
	size_t *count)
{
	char list[OPTION_LIST_CAPACITY];
	char *cursor;
	char *comma;
	size_t length;
	int status;

	*count = 0;

	/* Reads the list. */
	status = assignment_get(definition, "options", list, sizeof(list));
	if (status != 0) {
		if (errno == ENOENT)
			return 0;
		if (errno == EEXIST || errno == EOVERFLOW)
			errno = EINVAL;
		return -1;
	}
	if (list[0] == '\0')
		return 0;

	/* Takes the names between the commas, without the spaces around them. */
	for (cursor = list; cursor != NULL; cursor = comma) {
		comma = strchr(cursor, ',');
		if (comma != NULL)
			*comma++ = '\0';
		while (*cursor == ' ' || *cursor == '\t')
			cursor++;
		length = strlen(cursor);
		while (length != 0 && (cursor[length - 1U] == ' ' || cursor[length - 1U] == '\t'))
			cursor[--length] = '\0';
		status = add_name(names, count, cursor);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the names are read. */
	return 0;
}

/* Adds one listed name, which must be new and fit with its key in the definition. */
static int
add_name(
	char names[][RCCONF_SETTING_NAME_CAPACITY],
	size_t *count,
	const char *name)
{
	size_t length;
	size_t index;
	int named;
	int difference;

	/* A name the key "option-NAME" can carry, and room for it. */
	named = service_name_valid(name);
	length = strlen(name);
	if (!named || length > RCCONF_SETTING_NAME_CAPACITY - sizeof(OPTION_KEY_PREFIX) || *count == RCCONF_SETTING_MAX) {
		errno = EINVAL;
		return -1;
	}

	/* A name listed twice is a mistake. */
	for (index = 0; index < *count; index++) {
		difference = strcmp(names[index], name);
		if (difference == 0) {
			errno = EINVAL;
			return -1;
		}
	}
	memcpy(names[*count], name, length + 1U);
	(*count)++;

	/* Succeeded: the name is listed. */
	return 0;
}

/* Reads "option-NAME": a switch with its default and description, or a text with its description. */
static int
read_declaration(
	const char *definition,
	const char *name,
	struct service_option *option)
{
	char key[RCCONF_SETTING_NAME_CAPACITY];
	char declaration[OPTION_DECLARATION_CAPACITY];
	char *rest;
	char *word;
	size_t length;
	int difference;
	int status;

	/* Reads the line; a listed option without it is a mistake. */
	(void)snprintf(key, sizeof(key), OPTION_KEY_PREFIX "%s", name);
	status = assignment_get(definition, key, declaration, sizeof(declaration));
	if (status != 0) {
		if (errno == ENOENT || errno == EEXIST || errno == EOVERFLOW)
			errno = EINVAL;
		return -1;
	}
	memset(option, 0, sizeof(*option));
	(void)snprintf(option->name, sizeof(option->name), "%s", name);

	/* The kind, and after "switch" the default. */
	rest = split_word(declaration);
	difference = strcmp(declaration, "switch");
	if (difference == 0) {
		option->kind = SERVICE_OPTION_SWITCH;
		word = rest;
		rest = split_word(rest);
		difference = strcmp(word, "on");
		if (difference == 0) {
			option->on = 1;
		} else {
			difference = strcmp(word, "off");
			if (difference != 0) {
				errno = EINVAL;
				return -1;
			}
		}
	} else {
		difference = strcmp(declaration, "text");
		if (difference != 0) {
			errno = EINVAL;
			return -1;
		}
		option->kind = SERVICE_OPTION_TEXT;
	}

	/* The rest says what the option does. */
	length = strlen(rest);
	if (length == 0 || length >= sizeof(option->description)) {
		errno = EINVAL;
		return -1;
	}
	memcpy(option->description, rest, length + 1U);

	/* Succeeded: the option is declared. */
	return 0;
}

/* Ends the first word of the text and returns what follows the spaces after it. */
static char *
split_word(
	char *text)
{
	char *cursor;

	/* The word ends at a space. */
	cursor = text;
	while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t')
		cursor++;
	if (*cursor != '\0')
		*cursor++ = '\0';
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* The next word, or the end of the text. */
	return cursor;
}
