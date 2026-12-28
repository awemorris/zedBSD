# The browser's style engine and shadow trees

Status: design

This document is for anyone about to change how the browser engine keeps its
computed styles as a document changes, in particular with shadow trees. It
says when a style engine is kept, when it is made again, and which rules a
change must keep. All paths are relative to
`userland/desktop/libbrowser/`.

## Parts

A **style engine** (`css/cascade.c`) holds the sheets of one document and the
styles computed from them. Two owners keep an engine across changes of a
document:

- the page, for its own document (`page/page.c`, `page/sheets.c`);
- each window of a frame, for the frame's document
  (`bind/style-context.c`).

Both follow the same rules, and share the table of shadow trees and the
decision below (`bind/style-trees.c`).

Components that use web technology make many small shadow trees, each with its
own `<style>` or adopted sheets, and put them in and out as a script runs.
Making the engine again for each of them would style the whole document again.

## Recording a change

`dom/change.c` tells sheet changes of the document's own tree apart from those
of a shadow tree:

- A change of a set of sheets of the document's tree (a `<style>` or `<link>`
  element, its text or attributes, the document's adopted sheets, a CSSOM edit,
  a registered property) sets the document's flag. The engine is made again.
- A change of a shadow tree's set of sheets gives the shadow root a new
  **stamp** (a number never used twice in the process), sets a second flag,
  marks the tree's immediate host for its whole subtree to be styled again,
  and marks the outermost host for layout. A tree changed out of the document
  takes a new stamp too, so that putting it back is noticed. A move to another
  document gives every shadow root of it a new stamp.

## Bringing a kept engine up

The owner of an engine keeps a table of the shadow trees whose sheets the
engine has: each root's stamp, and what of its sheets reaches past the tree.
For a change of a shadow tree's set the owner:

1. makes the engine again for any other reason it has (the document's sheets,
   the base URL, the size, a sheet that arrived);
2. walks the document and its shadow trees once, collecting the sheets of the
   trees whose stamp differs, without touching the engine's list;
3. decides (`bind_style_trees_compare`);
4. takes the sheets of the changed and gone trees out of the engine
   (`css_engine_remove_scopes`), puts the collected ones after the rest, and
   replaces the table;
5. drops the kept styles the recorded marks reach
   (`css_engine_take_changes`).

The order of sheets counts only inside one tree: the cascade looks at one
tree's sheets as one group. So the whole set of a changed tree is replaced, and
it may move to the end of the list.

### When the engine is made again instead

A sheet that reaches past its tree cannot be taken out or put in alone. If a
tree that goes or comes has one of these, the engine is made again:

| What | Why |
| --- | --- |
| `@keyframes` | The name is looked up in the whole engine; the last one wins. |
| `@font-face` | The fonts read every sheet of the engine. |
| `@property` | The registration is for the whole engine. |
| `@layer` in the sheet itself | Its layers have places in the engine's list. |
| `@position-try` | The last one wins. |
| `@import` | A sheet that comes later needs a new engine. |
| counters or quotes | Such a sheet counts as one that reaches past its tree. Layout reuse is decided box by box: a box whose own part reads or sets a counter or a quote is built again, the others are taken. |
| a `<link>` element in the tree | Its sheet may not be there yet, or never come. |

It is also made again when the order of the sheets that reach past their trees
changed (by a tree with such a sheet moving), when the walk was cut short by
its depth, or when a step fails (memory, or a lane reading the engine). A tree
that keeps its sheets does not force this.

## Rules of the engine

- An engine holds each sheet added to it until it goes (`css_sheet_hold`), so
  a sheet taken out stays valid for the styles that came from it. The memory
  of such sheets counts toward the engine's limit.
- Parsed sheets are shared by their text and base URL, so a tree made again
  from a template is not parsed again.
- The engine keeps, for each tree, the numbers of its sheets, and a list of
  distinct sheets, so that an element is matched only against the sheets that
  can reach it. The position of a sheet inside its tree takes part in the sum
  that tells a pseudo-element's style apart, so that a change of order alone is
  noticed.
- The list of sheets changes only while no lane reads the engine
  (`EBUSY` otherwise).
- The `@property` registrations that hold are kept in a table by name, made
  again after the list of sheets or the environment of the media queries
  changes. Lanes only read it. A node of a custom property is never changed
  once made. The list that a child's custom properties start from (the
  parent's list with the registered properties that do not inherit at their
  initial values) is remembered for each list, in a memo each lane keeps of its
  own.

## What is computed again

The immediate host of a changed tree is styled again with all below it: the
new sheets reach only the tree, its host and the host's children that are
slotted into it, including through nested slots. Layout is marked on the
outermost host. Elements elsewhere keep their styles and boxes.

## Observing it

`BROWSER_WATCH=1` writes a line for each engine made (`page engine at=…
why=…` for the page, `engine at=… why=…` for a frame), where `why` names the
reason (`shadow:` reasons are those above). `BROWSER_STATS=1` counts the
engines made for pages and frames, the times shadow trees were swapped in a
kept engine, and each reason for falling back.

## Sheets of @import rules in the CSSOM

`rule.styleSheet` gives each `@import` rule of a sheet a child sheet of its
own (`bind/style-sheet.c`). The sheet of a `<style>` or `<link>` element, or
a child sheet, holds its children, one at most for each rule; a child holds its
parent and the rule's id. A child is made when a script first asks for it (the
styling only looks children up), and it stays while the parent lives, so that
`styleSheet` and `ownerRule` give the same objects even after the rule was
deleted.

- The child has its own list of rules, made from the text the styling fetched
  for the rule's URL. Editing it changes only that child's copy: two rules, or
  a rule and a `<link>`, that name one URL have two sheets.
- The styling reads the imports of a sheet in the order of their text. A child
  is matched to its rule by the text position of the rule's `@import`, in the
  original text or, for a sheet the CSSOM changed, in the serialized one
  (`css_rule_model_import_at`, `css_sheet_import_start`).
- Whether the document may read a child is decided in one place,
  `sheets_readable` in `page/sheets.c`, from the document's origin and the
  sheet's response: where it ended, whether a redirect changed origin, and the
  fetch mode. An `@import` is fetched without CORS, so a response header does
  not make a sheet of another origin readable. The natives that reach a child's
  rules refuse an unreadable sheet; the prelude decides nothing.
- A child's `href` is the URL the rule names, resolved, without its fragment,
  not where a redirect ended.
- The fetched sheets of a frame's document are in the page's table too, both
  those its `<link>` elements name and those its `<style>` elements import. The
  frame's engine asks for them through the host's `link_sheet`, and the frame's
  load waits for them (`sheets_frame_walk`). A `<style>` without an import is
  parsed by the frame's window alone.

## Where an SVG shape is placed

The lengths that place a shape and size it (x, y, cx, cy, r, rx, ry, width and
height) live in one place, the element's computed style.  The attributes are
presentation attributes in the cascade, so a style sheet, a `style` attribute,
a transition and an animation all reach them.  The drawing, the hit test, the
bounding box and the computed value read the same fields
(`svg_geometry_of` in `page/svg.c`).  Only a picture that no engine styles (an
`<img>` of SVG) reads the attributes.

A drawing keeps a copy of its element's lengths, not a pointer to the style,
since a computed style may be a scratch one that the next element overwrites.

A picture that was drawn is drawn again when the digest of the lengths changes
(`svg_hash_paint`).  Only a `foreignObject` has a layout box of its own; its box
takes the same lengths from its style (`layout_svg_foreign_style`).

An element inside an svg has no layout box.  For a script, its rectangle is
where the picture puts it: only the elements from the svg down to it are styled
and transformed, and its bounding box is mapped into the svg's box
(`page_svg_element_place`).  Its computed width, height and transform are taken
against the same viewport.
