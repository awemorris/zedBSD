/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expression being typed.
 */

#include "expression.h"

#include <string.h>

void calc_expression_clear(struct calc_expression *expression) { memset(expression, 0, sizeof(*expression)); }
int calc_expression_insert(struct calc_expression *expression, enum calc_kind kind, unsigned detail) { (void)expression; (void)kind; (void)detail; return 0; }
int calc_expression_insert_value(struct calc_expression *expression, const struct number *value) { (void)expression; (void)value; return 0; }
int calc_expression_insert_all(struct calc_expression *expression, const struct calc_expression *other) { (void)expression; (void)other; return 0; }
int calc_expression_delete_before(struct calc_expression *expression) { (void)expression; return 0; }
int calc_expression_delete_after(struct calc_expression *expression) { (void)expression; return 0; }
int calc_expression_set_caret(struct calc_expression *expression, int caret) { (void)expression; (void)caret; return 0; }
void calc_expression_close(struct calc_expression *expression) { (void)expression; }
int calc_expression_has_work(const struct calc_expression *expression) { (void)expression; return 0; }
int calc_kind_opens(enum calc_kind kind) { (void)kind; return 0; }
int calc_kind_ends(enum calc_kind kind) { (void)kind; return 0; }
int calc_expression_same(const struct calc_expression *left, const struct calc_expression *right) { (void)left; (void)right; return 0; }
size_t calc_expression_write(const struct calc_expression *expression, char *text, size_t size) { (void)expression; (void)size; text[0] = '\0'; return 0; }
int calc_expression_read(struct calc_expression *expression, const char *text, size_t length) { (void)expression; (void)text; (void)length; return 0; }
