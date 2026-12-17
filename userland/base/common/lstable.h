/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the ls* commands (lscpu, lsmem, lsipc, lsirq, lsblk, lsfd,
 * lslocks): the columns a command knows, the rows it fills, the choice of
 * columns the user makes with -o, and the four forms of output.
 *
 * A command describes its columns once, in a constant array, and refers to
 * a column by its index in that array.  It creates a table, lets the user
 * choose the columns, adds the rows in the order they are to be shown, sets
 * the cells, prints, and destroys the table:
 *
 *   table = lstable_create(columns, COLUMN_COUNT, "blockdevices");
 *   lstable_select(table, "+UUID", unknown, sizeof(unknown));
 *   row = lstable_add_row(table, NULL);
 *   lstable_set_text(row, COLUMN_NAME, "nvme0n1");
 *   lstable_set_size(row, COLUMN_SIZE, 512110190592);
 *   lstable_print(table, stdout);
 *   lstable_destroy(table);
 *
 * The output looks like the util-linux commands of the same names; it is
 * not meant to match them byte for byte.
 *
 * Conventions of every function here:
 *   - A function that can fail returns 0 or an errno value: EINVAL for an
 *     argument outside its range, ENOMEM when memory runs out, ENOBUFS
 *     when a caller's buffer is too small, EIO when the output stream
 *     reports an error.  It never sets errno for the caller to read,
 *     except lstable_add_row, which returns a pointer.
 *   - The table copies every string it is given; the caller's string may
 *     go away as soon as the call returns.
 *   - Text is taken as UTF-8.  A width is counted in code points (each
 *     byte that is not a continuation byte 10xxxxxx counts one column);
 *     wide characters are not measured.
 *   - Nothing is printed except by lstable_print and lstable_list_columns,
 *     and only to the stream they are given.
 */

#ifndef USERLAND_BASE_COMMON_LSTABLE_H
#define USERLAND_BASE_COMMON_LSTABLE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * A column's flags (struct lstable_column's flags).
 *
 * RIGHT pads the cell on the left in the aligned output, for numbers.
 * DEFAULT puts the column among those shown when the user names none, and
 * among those a "+COL" list adds to.  TREE draws the tree lines before the
 * cell's text in the aligned output; at most one column of a table has it.
 */
#define LSTABLE_COLUMN_RIGHT	0x01U
#define LSTABLE_COLUMN_DEFAULT	0x02U
#define LSTABLE_COLUMN_TREE	0x04U

/*
 * The forms of output (lstable_set_format's format).
 *
 * ALIGNED: the cells padded to the width of their columns, one space
 * between columns, the last column not padded, headings first.
 * RAW: the cells separated by one space and not padded, every unsafe byte
 * escaped, headings first (util-linux -r).
 * PAIRS: NAME="value" for each cell, separated by one space (util-linux -P).
 * JSON: one object with one array of row objects (util-linux -J).
 */
#define LSTABLE_FORMAT_ALIGNED	0U
#define LSTABLE_FORMAT_RAW	1U
#define LSTABLE_FORMAT_PAIRS	2U
#define LSTABLE_FORMAT_JSON	3U

/*
 * The options of the output (lstable_set_format's flags).
 *
 * NO_HEADINGS leaves out the line of headings in ALIGNED and RAW (-n).
 * ASCII draws the tree with ASCII characters instead of the box-drawing
 * ones (-i, or a locale whose codeset is not UTF-8).
 * BYTES shows a size cell as its exact number of bytes instead of the
 * short form with a unit (-b).
 */
#define LSTABLE_NO_HEADINGS	0x01U
#define LSTABLE_ASCII		0x02U
#define LSTABLE_BYTES		0x04U

/*
 * The most columns a choice may hold, counting a column named twice twice.
 * A list longer than this is refused with EINVAL; no command has nearly as
 * many columns.
 */
#define LSTABLE_SELECTED_MAX	64U

/*
 * The size of the buffer lstable_select writes an unknown column's name
 * into that is always large enough: longer names are cut to fit.
 */
#define LSTABLE_NAME_MAX	32U

/*
 * The size of a buffer that always holds lstable_format_size's text: the
 * longest is "1023.9K" and the like, seven characters and the NUL; the
 * byte count of the largest 64-bit value is twenty digits and a "B".
 */
#define LSTABLE_SIZE_TEXT_MAX	24U

/*
 * One column a command knows.
 *
 * The command keeps its columns in a constant array that outlives the
 * table; the table keeps a pointer to it and never writes it.
 *
 * name is the column's name in upper case as the user writes it after -o
 * and as the heading shows it ("NAME", "MAJ:MIN", "FSUSE%"); names are
 * unique within one array, at most LSTABLE_NAME_MAX - 1 bytes, and not
 * empty.  The JSON key and the PAIRS key are made from it (see
 * lstable_print).  help is the one-line description that
 * lstable_list_columns prints after the name.  flags are LSTABLE_COLUMN_*.
 */
struct lstable_column {
	const char *name;
	const char *help;
	unsigned int flags;
};

/*
 * A table: the command's columns, the user's choice of them, the form of
 * output, and the rows.  Created by lstable_create, which allocates it;
 * freed with everything it holds by lstable_destroy.  Opaque to commands.
 */
struct lstable;

/*
 * One row of a table.  Allocated by lstable_add_row and owned by its table:
 * the pointer stays valid until lstable_destroy, which frees it.  Opaque.
 */
struct lstable_row;

/*
 * Creates an empty table of the given columns.
 *
 * columns: the command's array of column_count columns (1 to 255), which
 * must outlive the table.  json_root: the name of the JSON array
 * ("blockdevices", "lscpu", "memory", "ipclimits"), not NULL, copied.
 *
 * The new table shows the DEFAULT columns in the order of the array, in
 * the ALIGNED form with no flags.
 *
 * Returns the table, or NULL when memory runs out or an argument is out
 * of range (column_count 0 or over 255, a NULL pointer, a column whose name
 * is empty, NULL or too long, or two columns with TREE).
 */
struct lstable *lstable_create(const struct lstable_column *columns, size_t column_count, const char *json_root);

/*
 * Frees a table, its rows and every string it copied.  NULL is accepted
 * and does nothing.
 */
void lstable_destroy(struct lstable *table);

/*
 * Chooses the columns shown from the argument of -o (or --output).
 *
 * list: names separated by commas, matched without regard to case against
 * the columns' names.  When the list begins with '+', the named columns are
 * added after the columns chosen so far (the DEFAULT columns, unless an
 * earlier call chose others); otherwise they replace them.  Only the first
 * element may carry the '+'.  A column may be named more than once and is
 * then shown more than once.  Each call starts from the choice the previous
 * call left, so "-o NAME -o +SIZE" shows NAME and SIZE.
 *
 * unknown: a buffer of unknown_size bytes (unknown_size at least 1) into
 * which the first element that names no column is written, cut to fit and
 * terminated, so that the command can say which; written as "" on success.
 * NULL with unknown_size 0 is accepted when the command does not want it.
 *
 * Returns 0 and replaces the choice; or, leaving the choice as it was:
 * EINVAL for an element that names no column (including an empty element,
 * as in "NAME,,SIZE" or a list that is only "+"), or for a choice of more
 * than LSTABLE_SELECTED_MAX columns, or a NULL table or list; ENOMEM.
 */
int lstable_select(struct lstable *table, const char *list, char *unknown, size_t unknown_size);

/*
 * Chooses every column, in the order of the command's array (-O).
 *
 * Returns 0, or EINVAL for a NULL table or when the command has more than
 * LSTABLE_SELECTED_MAX columns.
 */
int lstable_select_all(struct lstable *table);

/*
 * Tells whether a column is among those chosen, so that a command can skip
 * collecting what no chosen column shows (statvfs for FSAVAIL, and the
 * like).
 *
 * Returns 1 when it is chosen, 0 when it is not, or for a NULL table or a
 * column index out of range.
 */
int lstable_column_shown(const struct lstable *table, size_t column);

/*
 * Sets the form of output and its options.
 *
 * format: LSTABLE_FORMAT_*.  flags: LSTABLE_NO_HEADINGS, LSTABLE_ASCII and
 * LSTABLE_BYTES, or-ed.  May be called at any time before lstable_print;
 * the last call counts.
 *
 * Returns 0, or EINVAL for a NULL table, an unknown format or an unknown
 * flag (the table is then unchanged).
 */
int lstable_set_format(struct lstable *table, unsigned int format, unsigned int flags);

/*
 * Adds a row after every row added so far.
 *
 * parent: NULL for a row at the top of the tree; otherwise a row of the same
 * table under which the new row is drawn one level deeper.  Rows are shown
 * in the order they are added, so a tree is added depth first: the parent
 * must be the last row added, or one of that row's ancestors.  A table
 * whose rows all have a NULL parent is a plain list.
 *
 * Returns the new row, whose cells are all unset; or NULL with errno set:
 * EINVAL for a NULL table, a parent of another table, or a parent that is
 * neither the last row nor one of its ancestors; ENOMEM.
 */
struct lstable_row *lstable_add_row(struct lstable *table, struct lstable_row *parent);

/*
 * Sets a cell to a text, shown as it is; a JSON string.
 *
 * row: a row of a table.  column: the index of the column in the command's
 * array.  text: not NULL, copied; may be empty (an empty cell is "" in
 * JSON, not null).  A cell set again takes the new value.
 *
 * Returns 0, or EINVAL for a NULL row or text or a column out of range, or
 * ENOMEM (the cell then keeps its earlier value).
 */
int lstable_set_text(struct lstable_row *row, size_t column, const char *text);

/*
 * Sets a cell to an unsigned number, shown in decimal; a JSON number.
 *
 * Returns 0, or EINVAL for a NULL row or a column out of range, or ENOMEM.
 */
int lstable_set_number(struct lstable_row *row, size_t column, uint64_t number);

/*
 * Sets a cell to a signed number, shown in decimal with a '-' when it is
 * negative; a JSON number.
 *
 * Returns 0, or EINVAL for a NULL row or a column out of range, or ENOMEM.
 */
int lstable_set_signed(struct lstable_row *row, size_t column, int64_t number);

/*
 * Sets a cell to a truth value, shown as "1" or "0" (lsblk's RM and RO); in
 * JSON true or false.  Any nonzero value is true.
 *
 * Returns 0, or EINVAL for a NULL row or a column out of range, or ENOMEM.
 */
int lstable_set_bool(struct lstable_row *row, size_t column, int value);

/*
 * Sets a cell to a size in bytes.
 *
 * Without LSTABLE_BYTES at the time of printing, it is shown as
 * lstable_format_size writes it and is a JSON string ("931.5G"); with
 * LSTABLE_BYTES it is shown as the decimal number of bytes and is a JSON
 * number.  The choice is made when the table is printed, so the order of
 * lstable_set_format and this call does not matter.
 *
 * Returns 0, or EINVAL for a NULL row or a column out of range, or ENOMEM.
 */
int lstable_set_size(struct lstable_row *row, size_t column, uint64_t bytes);

/*
 * Prints the table: the chosen columns of every row, in the chosen form.
 *
 * A cell that was never set is unset: it shows as nothing in ALIGNED and
 * RAW (the width of its column is still kept in ALIGNED), as "" in PAIRS,
 * and as null in JSON.
 *
 * ALIGNED:
 *   - The headings are the columns' names.  A column is as wide as its
 *     widest heading or cell; in the TREE column the tree's prefix (two
 *     columns per level below the top) counts in the cell's width.
 *   - Cells are separated by one space.  A RIGHT column's cell is padded on
 *     the left, any other on the right; the last column of a line is not
 *     padded on the right, and a line has no trailing spaces.
 *   - The tree's prefix of a row at depth d (top level is 0) is, for each
 *     ancestor level 1..d-1, "│ " when the ancestor at that level has a
 *     later sibling and "  " when it has not; then "├─" when the row has a
 *     later sibling and "└─" when it is the last of its parent's children.
 *     With LSTABLE_ASCII the characters are "| ", "|-" and "`-".  A row at
 *     depth 0 has no prefix.
 * RAW:
 *   - The headings (unless NO_HEADINGS) and each row's cells separated by
 *     one space, with no padding and no tree.  Every byte of a cell that is
 *     a space, a control character (below 0x20, or 0x7f) or a backslash is
 *     written as "\x" and two lower-case hexadecimal digits ("\x20").
 * PAIRS:
 *   - For each cell KEY="value", separated by one space; headings are not
 *     printed.  KEY is the column's name with every character that is not
 *     a letter, a digit or '_' replaced by '_' (MAJ:MIN gives MAJ_MIN,
 *     FSUSE% gives FSUSE_).  In the value, '"', '\\', '`', '$' and every
 *     control character are written as "\x" and two lower-case hex digits.
 * JSON:
 *   - Exactly this layout, with the rows in the order added and no
 *     nesting (a tree is shown flat; a command that wants the parent shows
 *     it in a column of its own, like lsblk's PKNAME):
 *
 *       {
 *          "ROOT": [
 *             {"key1": value1, "key2": value2},
 *             {"key1": value1, "key2": value2}
 *          ]
 *       }
 *
 *     where ROOT is json_root, each key is the column's name in lower case,
 *     each value is a string, a number, true, false or null as the cell's
 *     setter says, and every line ends with a newline.  An empty table is
 *     "{\n   \"ROOT\": [\n   ]\n}\n".  NO_HEADINGS does not apply.  In a
 *     string, '"' is written as \", '\\' as \\, and every byte below 0x20
 *     as \u00 and two lower-case hex digits; other bytes are written as
 *     they are.
 *
 * Returns 0, or EINVAL for a NULL table or stream, or EIO when the stream
 * reports an error (ferror after the writes, or a failed fflush).  Output
 * written before an error stays written.
 */
int lstable_print(struct lstable *table, FILE *out);

/*
 * Prints every column of the command, one per line, as the name padded to
 * the widest name, two spaces and the help text (for --list-columns and
 * the end of -h).
 *
 * Returns 0, or EINVAL for a NULL table or stream, or EIO as lstable_print.
 */
int lstable_list_columns(const struct lstable *table, FILE *out);

/*
 * Writes a size in bytes in the short form with a binary unit.
 *
 * Below 1024 it is the number and "B" ("0B", "512B", "1023B").  Otherwise
 * the unit is the largest of K, M, G, T, P, E (1024, 1024^2, ... 1024^6)
 * not larger than bytes, and the value is bytes divided by the unit,
 * rounded half up to one decimal place.  A decimal ".0" is left out
 * ("1K", "1.5K", "931.5G").  When the rounding reaches 1024 of a unit and a
 * larger unit exists, the next unit is used ("1M" instead of "1024K").
 *
 * text: a buffer of size bytes; LSTABLE_SIZE_TEXT_MAX is always enough.
 *
 * Returns 0; or ENOBUFS when the text does not fit (text is then "" when
 * size is at least 1); or EINVAL for a NULL text or a size of 0.
 *
 * Hand calculation of the rounding: the tenths digit is
 * (remainder * 10 + unit / 2) / unit, where remainder is bytes modulo the
 * unit; a digit of 10 carries into the whole part.
 */
int lstable_format_size(uint64_t bytes, char *text, size_t size);

/*
 * Tells whether the current locale's codeset is UTF-8, so that the tree may
 * be drawn with box-drawing characters (nl_langinfo(CODESET) is "UTF-8" or
 * "utf8", without regard to case).  The caller has run setlocale.
 *
 * Returns 1 when it is, 0 when it is not.
 */
int lstable_utf8_locale(void);

#endif
