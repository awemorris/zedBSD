/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Byte-preserving iCalendar reader, writer, tree editor and text helpers.
 *
 * A parsed file keeps a copy of its original bytes and builds a tree of
 * components (ce_part) and content lines (ce_line) over them.  Untouched
 * lines and components keep their original folding, line endings, case,
 * blank lines and unknown content byte for byte when written back.
 */

#ifndef CALENDAR_CORE_ICAL_H
#define CALENDAR_CORE_ICAL_H

#include <stddef.h>

/* An iCalendar file: its bytes, and a tree of parts and lines over them. */
struct ce_ics;

/* One BEGIN ... END component in an iCalendar file. */
struct ce_part;

/* One content line of a component, folded or not. */
struct ce_line;

/* Hard limits enforced when reading, modifying and writing an iCalendar file. */
#define CE_ICS_MAX		(4U * 1024U * 1024U)
#define CE_ICS_LINES		100000U
#define CE_ICS_LINE_MAX		(1024U * 1024U)
#define CE_ICS_DEPTH		8U

int ce_ics_read(const void *bytes, size_t length, struct ce_ics **ics);
int ce_ics_whole(const struct ce_ics *ics);
int ce_ics_write(const struct ce_ics *ics, char **text, size_t *length);
void ce_ics_free(struct ce_ics *ics);
struct ce_part *ce_ics_root(struct ce_ics *ics);
struct ce_part *ce_part_next(struct ce_part *parent, const char *name, struct ce_part *after);
const char *ce_part_name(const struct ce_part *part);
struct ce_line *ce_line_next(struct ce_part *part, const char *name, struct ce_line *after);
const char *ce_line_name(const struct ce_line *line);
const char *ce_line_value(struct ce_line *line);
int ce_line_parameter(struct ce_line *line, const char *name, char *value, size_t room);
int ce_part_set(struct ce_part *part, const char *name, const char *parameters, const char *value);
int ce_part_add(struct ce_part *part, const char *name, const char *parameters, const char *value, struct ce_line **line);
int ce_line_replace(struct ce_line *line, const char *parameters, const char *value);
void ce_line_remove(struct ce_line *line);
int ce_part_new(struct ce_part *parent, const char *name, struct ce_part *before, struct ce_part **part);
int ce_part_copy(struct ce_part *parent, const struct ce_part *from, struct ce_part **part);
void ce_part_remove(struct ce_part *part);
int ce_text_read(const char *value, char **text);
int ce_text_write(const char *text, char **value);
size_t ce_list_next(const char *value, size_t at, char separator, const char **item, size_t *length);

#endif
