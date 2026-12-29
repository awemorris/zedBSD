/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cloud service filename rules, safe local presentation names, and stable
 * identifier suffixes.
 */

#ifndef CLOUDSYNC_NAMES_H
#define CLOUDSYNC_NAMES_H

#define CL_NAMES_ANY		0U	/* the service takes any name */
#define CL_NAMES_ONEDRIVE	1U

const char *cl_name_refused(unsigned rules, const char *name);				/* NULL, "name" or "long" */
void cl_name_suggest(unsigned rules, const char *name, char out[256]);			/* a name the service takes */
void cl_name_shown(const char *name, const char *id, char out[256]);			/* what the folder shows for a service's name */
void cl_name_numbered(const char *shown, const char *id, unsigned digits, char out[256]);	/* "map (a1b2).pdf" */
void cl_name_link(const char *shown, char out[256]);					/* with ".url" after it */
void cl_name_beside(const char *name, int folder, const char *what, char out[256]);	/* "name (what).ext" */
int cl_name_same_folded(const char *a, const char *b);					/* ASCII letters only */
void cl_id_mark(const char *id, char out[17]);

#endif
