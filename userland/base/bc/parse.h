/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parses one line of bc into a tree.
 */

#ifndef KERN_BC_PARSE_H
#define KERN_BC_PARSE_H

#include "userland/base/bc/lex.h"
#include "userland/base/bc/program.h"

/*
 * Parses the statements of the next line.  Returns 0 with them in tree (NULL
 * when the line has none), 1 at the end of the source or after quit, and -1
 * for an error, which is reported and the rest of the line skipped.
 */
int bc_parse_line(struct bc_lexer *lexer, struct bc_node **tree);
void bc_node_free(struct bc_node *node);
void bc_function_free(struct bc_function *function);

#endif
