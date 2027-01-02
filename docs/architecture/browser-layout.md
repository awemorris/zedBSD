# The browser's layout: what a box is given, and the layouts it keeps

Status: design

This document is for anyone about to change how the browser engine lays out a
box, or what it remembers of a layout it has made. It says what a layout may
read, which layouts are kept and under which keys, when a height counts as
definite, and how to check a change. All paths are relative to
`userland/desktop/libbrowser/layout/`.

## The rule

A layout of a box is a function of what the box is given. The same box, in the
same style, with the same content, given the same things, comes out the same,
whatever was laid out before it and on whichever thread. Everything below
follows from this rule: a kept layout may be put back only when everything the
layout reads is the same as when it was made.

What a box is given:

| What | Where it is |
| --- | --- |
| Its room (the width, or the cross size for an item) | the argument of the layout |
| The height of its containing block, and whether that is definite | `containing_height` and `containing_height_definite` of the tree |
| Whether the box's own height, in pixels, is a definite one | `height_indefinite` of the box |
| What is being measured (a max-content or a min-content width) | `measuring`, `max_content_level`, `narrowest` of the tree |
| What is around it | `layout_given_around()` (`given.c`) |

A layout writes the box and what is below it, and nothing outside. The layout
runs on several threads (`parallel.c`, `fork.c`), each with its own copy of the
fields of the tree that change; a value that a layout leaves in its parent or
in a sibling would depend on the order.

## What is around a box

`layout_given_around()` makes one number of the things, other than the room and
the containing block's height, that a parent writes on a box or holds for it:
the axes the box is laid out in, the height a table keeps for a wrapper, the
room of an item laid out along its row, the width limits set aside while the
content is measured, and, for a grid, the sizes of the parent that the
percentage limits of its repeated tracks are of.

Every key of a kept layout contains this number. When a layout is made to read
something more of its surroundings, add it there, in the one place, and not to
a single key. Fold only what the box can read: the width of the parent is
folded for a grid with a percentage limit and for no other box, because each
thing folded without need makes the layouts of a resized page again.

## The layouts kept

| What is kept | Where | Key |
| --- | --- | --- |
| The layouts of an item of a flex container or a grid (16) | `struct layout_memo`, `flex.c` | the item's style and state, and `flex_memo_context()` |
| The max-content widths of a box (4) | `struct layout_kept_width`, `position.c` | `position_max_content_key()` |
| The min-content widths of a box (3) | `struct layout_kept_narrow`, `position.c` | the fields of the structure |
| How high a box was beside a float (4) | `struct layout_tall`, `block.c` | the width, the kind of layout and the containing height |
| The words of a block | `struct layout_cuts`, `inline.c` | the fonts' serial |
| The boxes of the tree before | `reuse.c` | the element, its style, and the room and height it was given |

Percentages of a height are the reason a containing block's height is in the
keys. Many boxes never read it, and a key that always had it would miss where
only the height of the parent changes. `position_height_read()`,
`flex_memo_height_free()` and `flex_definite_free()` say, from the styles below
a box, that a layout does not read it. They may say "reads" of a box that does
not, never the other way.

## When the height of an item of a column is definite

An item of a flex column is laid out at the height the container gives it. What
is inside may read that height only when it is definite; otherwise a percentage
of it is automatic, and a row inside does not stretch its items into their
ratios. `flex_main_definite()` answers this for a container: its height is in
pixels and it was not itself marked indefinite, or it has an aspect-ratio and is
not being measured. The container marks its items (`height_indefinite`).

The mark is for what is inside. The item itself has the height: a width carried
over from the height by the item's own aspect-ratio is made from the given
height, whether it is definite or not (`position_given_height()`).

While a width is measured, the room is `LAYOUT_MEASURE_ROOM` or more. It is not
a size: a percentage of it bounds nothing. Code that reads the width of a parent
compares it with `LAYOUT_MEASURE_ROOM` first.

## The width of the content

There is no separate calculation of the narrowest and the widest width of a
content. The content is laid out in no room (`layout_narrowest()`) or in
`LAYOUT_MEASURE_ROOM`, and the boxes are walked for how wide they came out
(`position_measured_width()`). The items of a grid and the cells of a table are
measured in the same way, one by one. So what a percentage does is decided
where the width is read, and after such a measurement the box's frame has to be
made again (`layout_box_model()`): its percentages were of no room.

What a percentage is of, while a width is measured:

| Percentage | In the narrowest width | In the widest width |
| --- | --- | --- |
| A width of a picture, a text field, a list or a slider | makes the box nothing | as if there were none |
| A maximum width of a picture | makes the box nothing | as if there were none |
| A maximum width of a control, any of a button or a check box | as if there were none | as if there were none |
| A padding of a table cell | nothing | nothing |
| A width of a table's column | as if there were none | the table is as wide as the share asks for |

`layout_replaced_compressed()` answers the first three rows, and
`layout_replaced_basis()` gives the width to take the percentages of. The
percentages of a table's columns count from the left until they come to a
hundred; where they leave nothing to a column that has content, the table wants
`TABLE_WIDEST`. When the cells are laid out, a percentage of their padding is of
the width of the table.

## The natural size and the ratio of a replaced box

`layout_replaced_size()` sizes a picture, a canvas, a frame, a video and an
`<svg>`: what the style gives, else the natural size, else the other side
through the ratio, all within the limits.

The natural size of an `<svg>` is what its width and height attributes say,
whatever the style puts over them. The cascade keeps it apart from the style's
sizes (`css_style.svg_natural`), so the layout reads no attribute:

| Attribute | The side |
| --- | --- |
| A length in any unit, a calculation, a number, or a `var()` that gives one | that length, not below zero |
| A percentage, or no attribute | none |
| A `var()` that gives no length | zero |

`layout_svg_natural()` turns it into the coordinates of the box and adds the
ratio: that of two sides above zero, else the viewBox's
(`img_bitmap.box_ratio`). Everything that asks for the size or the ratio of an
`<svg>` asks this function.

| Natural size | Both sides automatic |
| --- | --- |
| A width | the width, and the height through the ratio (the `aspect-ratio` of the style first) |
| Only a height | the height, and the width through the ratio |
| Only a ratio | fills the room, and measures as nothing (`layout_replaced_fills()`) |
| Nothing | 300 by 150 |

A frame and a video without a picture have a default size and no natural one:
with an `aspect-ratio` they have only a ratio.

The limits of an automatic height limit an automatic width through the ratio of
the style (`layout_carried_limits()`): that of a block that fills its room, of an
item in the width of a grid's column, and of what shrinks to its content. A
limit that comes out below zero is zero, not "no limit".

## Checking a change

Three settings of the environment compare the kept layouts with new ones, and
none of them may report a difference that the unchanged engine does not:

| Setting | What it does |
| --- | --- |
| `BROWSER_LAYOUT_MEMO_VERIFY=1` | makes each layout that a memo answers, compares, and stops at the first difference |
| `BROWSER_LAYOUT_CACHE=verify` | builds and lays out the whole tree beside the one that used the tree before, and reports `layout mismatch line=` |
| `BROWSER_LAYOUT_PARALLEL=verify` | compares a layout on several threads with the one on a single thread |

They show that a key lacks something. They do not show that a size is right:
both layouts can be wrong in the same way. Compare the sizes with the
specification, or with another browser, as well.
