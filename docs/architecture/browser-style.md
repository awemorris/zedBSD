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
  a registered property) sets the document's flag. The page brings its engine
  up to the new sheets ("Bringing the page's engine up to its sheets"); a
  frame's engine is made again.
- A change of a shadow tree's set of sheets gives the shadow root a new
  **stamp** (a number never used twice in the process), sets a second flag,
  marks the tree's immediate host for its whole subtree to be styled again,
  and marks the outermost host for layout. A tree changed out of the document
  takes a new stamp too, so that putting it back is noticed. A move to another
  document gives every shadow root of it a new stamp.

## Bringing the page's engine up to its sheets

When the document's set of sheets changed, or a fetched sheet arrived
(`page_update_styles`), the page does not make a new engine. The engine of the
page is kept, so the styles it computed, the layout's boxes and the transitions
go on with it:

1. `css_engine_sheets_begin` notes the engine's list of sheets and takes the
   author's sheets out of it. The engine still holds them.
2. `page_sheets_add` adds the page's sheets as they are now, in the same engine
   (the same walk as for a new engine, so fetches, load events, fonts and the
   table of shadow trees are done there too).
3. `css_engine_sheets_end` compares the two lists. The part between their
   common start and common end is what differs: a sheet that came, went or was
   replaced, or one whose element, parent (where an implicit `@scope` starts),
   tree or media lists changed. It makes old the kept styles that the differing
   sheets may reach, and tells what they ask.

No step between 1 and 3 may read the engine's list or compute a style.

| The differing sheets have | What happens |
| --- | --- |
| nothing a style can see (an empty sheet, a link not there yet, a preload) | No style is made old. |
| only `@font-face` | The gathering (`page_fonts_gather_sheets`) reconciles the document's active list of faces with the sheets just gathered: faces that enter or leave mark their families so boxes naming them are laid out again, a change in relative order marks the whole layout, and the text system's face order is updated to match. |
| style rules | The kept styles whose element has an id, type or class that a rule of them is looked up by are made old. |
| `@keyframes` | The kept styles that name an animation are made old, and the document's node is marked for layout (a pseudo-element's animation shows only there). |
| `@property`, `@layer` (also through an `@import`) or `@position-try` | A new engine is made. |

No selector is matched in choosing: an element is chosen by its keys alone. A
rule under no key (universal, such as `*` or `:hover` on its own) makes every
kept style old, and so does choosing more than one in eight of them, because a
few old styles among kept ones cannot share with each other. What the changed
styles differ in reaches the descendants through the usual comparison of a
computed style with the kept one.

The page makes a new engine as before for: the other reasons of the cache
(`BROWSER_LAYOUT_CACHE=off`, visited links, the engine's size), a step that
fails (memory), an engine whose table of shadow trees is not known to be
right, and `BROWSER_SHEETS=anew`, which asks for the old way at every change.

An engine that a new one replaces is kept until the next layout is built, at
most three of them (`PAGE_STYLE_RETIRED_MAX`), chained from the newest
(`page->retired_css`) to the oldest (`css_engine_previous`). Until then the
boxes of the last layout hold their styles, and a transition starts from what
the last layout showed: `cascade_style_before` answers with the oldest style of
the chain. When three are kept already, the engine being replaced is destroyed
at once and is not joined to the chain, so a script that adds many sheets
before a layout holds no more. `page_styles_settle` releases the chain once the
new layout stands, and `page_destroy` releases it with the page; both go
through `page_styles_retired_release`, the newest first. Nothing else may free
one of them.

## Bringing a kept engine up

The owner of an engine keeps a table of the shadow trees whose sheets the
engine has: each root's stamp, and what of its sheets reaches past the tree.
For a change of a shadow tree's set the owner:

1. makes the engine again for any other reason it has (the base URL, the size;
   for a frame also the document's sheets and a sheet that arrived; the page
   takes those in as described above, which includes the shadow trees);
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
| `@keyframes` | The name is looked up in the sheets of one tree, for styles anywhere in it; the last one whose media hold wins. |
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
- The split of an element's class attribute into the atoms a sheet names is
  cached, and forgotten each time a sheet is added: a word that no sheet named
  before may be named by the new one.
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
- Parser and value nesting limits bound C-stack recursion across parsing and
  parallel matching: pseudo-class selector lists and `&`-expanded nesting
  selectors are capped at 128 levels (`PARSER_SELECTOR_DEPTH_MAX`), math
  calculations at 100 (`VALUES_MATH_NEST_MAX`), general value functions and
  parentheses at 128 (`VALUES_NEST_MAX`, checked for both ordinary properties
  and typed registered custom properties), and nested style rules at 64
  (`PARSER_STYLE_DEPTH_MAX`, with deeper bodies kept as declarations).

## Highlight pseudo-elements

`::selection`, `::highlight()` and `::target-text` make no box: a paint asks for their style over each element,
inherited from the same highlight above (`css_engine_compute_highlight`). Text a URL names takes black on pale purple
where its rules give neither a color nor a ground; `getComputedStyle` gives only what the rules give. A highlight's
`currentcolor` in `color` takes the color of the layer painted below it. A change of `::target-text` rules alone is not
a change of a page that names no text.

## What is computed again

The immediate host of a changed tree is styled again with all below it: the
new sheets reach only the tree, its host and the host's children that are
slotted into it, including through nested slots. Layout is marked on the
outermost host. Elements elsewhere keep their styles and boxes.

## Observing it

`BROWSER_WATCH=1` writes a line for each engine made (`page engine at=…
why=…` for the page, `engine at=… why=…` for a frame), where `why` names the
reason (`shadow:` reasons are those above). It also writes `page sheets at=…
why=… asks=… retired=… of=…` each time the page's sheets are taken in anew:
`asks` is what the differing sheets ask (`CSS_SHEET_WIDE_*` and
`CSS_SHEET_HAS_RULES`), and `retired` of the `of` kept styles were made old; a
refusal is followed by the line of the new engine. `BROWSER_STATS=1` counts the
engines made for pages and frames, the times the page's engine was kept
through a change of its sheets (`style.page.sheets.kept.count`), the times
shadow trees were swapped in a kept engine, and each reason for falling back.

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

## Web fonts

Each document's active `@font-face` rules are tracked in cascade order across
sheet gatherings (`page/fonts.c`). A gathering reads an engine that holds all
the document's sheets: `page_sheets_add` calls `page_fonts_gather_sheets` once
they are in, and `page_fonts_add_frame` does the same for a frame's engine
(scratch engines skip it under `fonts_apart`). Only the faces of the document
tree's sheets whose media hold are taken (`css_engine_sheet_fonts`), and of
those only the rules whose `@media` holds; a shadow tree's `@font-face` rules
are used nowhere. When what these media answer changes
(`css_engine_font_media`, a change of the viewport or the resolution), the
faces are gathered again before the layout. Each sheet face records its 1-based rank (`place`) in the
current list; duplicate rules in the same document share one entry and keep
the later rank. Unchanged or returning sheet faces whose source URLs are
base-independent match their expected slot by cached source atoms without
resolving URLs or allocating.

- **Unlisted faces stay in the table**: When a rule leaves a document's
  sheets, its entry is not freed; `place` becomes zero, so font matching and
  `document.fonts.load` ignore it while any fetch already under way finishes.
  When the same rule returns, it reuses the loaded entry without fetching
  again. A settled failed or expired unlisted entry is reset
  (`text_reset_face`) and tried anew on return without allocating a new slot.
- **`local()` sources**: the name is looked up among the full names and
  PostScript names (the `name` table, ignoring ASCII case) of the bundled
  fonts only, those of `text_default_path` (`text/local.c`, read once for the
  process); the host's fonts are not consulted. A family name or a generic
  such as `sans-serif` names no face. A source no font has is dropped when the
  face is declared, so it takes none of the fetches; one found comes at once,
  with no request, cache or `font-src` check, and a `url()` after it is not
  asked for.
- **Faces with nothing to fetch**: A rule whose `src` names only `local()`
  sources no bundled font has, or an empty `url()`, is in the list and in
  `document.fonts`, but is not declared to the text system, so text naming it
  is drawn by the next family; loading it fails with a `NetworkError`.
- **Invalidation**: Faces entering or leaving the active list (`0` to nonzero
  or back) queue a family-wide change (coalesced per family) so every box
  naming that family is laid out again, including characters outside the
  face's `unicode-range`, because adding or removing a face can change which
  weight or style composite the family picks. Among the changes of the page's
  own active list, only a change in the relative order of faces present both
  before and after triggers a whole layout. A whole layout also follows when a
  frame's faces change, when a failed face is told to the text system, and
  when memory for the marks runs out.
- **Order and `FontFace`**: Whenever the active list or its order changes,
  `fonts_reorder` sends the full ordered list to `text_order_faces`
  (`text/font.c`): active sheet faces in ascending `place` order first,
  followed by live script-added `FontFace` entries (`document.fonts.add`) in
  declaration order. Later entries take precedence within each composite, so
  script `FontFace` entries win over sheet `@font-face` rules of the same
  family even when a sheet is added later. Script `FontFace` entries are kept
  apart from sheet entries (`script_id != 0`) and tracked by `dropped` rather
  than `place`.
- **Exposing sheet faces to `document.fonts`**: Each active sheet
  face carries a fresh `sheet_id` assigned from the same counter as
  `script_id` whenever it becomes visible in `document.fonts`, plus a copy of
  its non-`src` descriptors captured at parse time (`css/parser.c`). The C side
  holds only ids and never retains JS objects: `document.fonts` queries the
  ordered list of `(id, state)` pairs (`fontsList`), materializes `FontFace`
  objects lazily when enumerated, matched by `load()`, or reported by
  `loadingdone`/`loadingerror` (`fontsDescribe`, `fontsMatching`), and
  disconnects materialized objects whose id leaves the list (continuing any
  in-flight fetch via the shared leader).

### Letting fonts go

A face that leaves the page's choice (an unlisted sheet face, a script
`FontFace` taken away, or a face only loaded under a family no text names)
keeps its file and its text system slot, so a return needs no fetch. The page
keeps at most `PAGE_FONTS_KEEP_COUNT` (64) such faces and
`PAGE_FONTS_KEEP_BYTES` (16 MiB); `page_fonts_collect`, before each layout,
lets go of the ones that left longest ago. A sheet face let go goes back to
declared and is fetched again when a rule names it; a script face's table
entry is removed (its `FontFace` object declares it anew from its source when
added again).

A glyph run of a layout or a painting names a slot by number, so a slot is not
closed at once. `text_retire_face` retires a slot no open member draws with,
under a new select serial, and advances the preparation serial; no box of an
earlier layout is taken. `text_close_retired` closes a retired slot only once
every layout tree the page keeps (its own, the one before, a skipped
content's, the frames') was prepared under that serial or a later one; a view
transition, or a tree whose serial is unknown, keeps everything. A closed slot
is used first by the next face that opens; a view that draws with its own text
system notices the new file in the slot and forgets its glyphs.

When a face finds no free slot, every face that left is let go and the new one
stays arrived until a later layout has closed their slots; it fails only if
none is free then.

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

## Container queries

A rule under `@container` is judged only after its selector matched. The size
features are asked of the box the last layout gave the container, and an
element whose containers' sizes, fonts or zooms changed is styled again after
the layout. `style()` compares with the container's computed value: the query's
value is computed as if it were declared on the container (its references,
the CSS-wide keywords, and for a registered property its syntax, its lengths
in the container's font and containers, and its colors in the container's
color scheme), and `style(--x)` asks whether the value differs from the
initial one. The `style()` of an `if()` is judged the same way for the element
itself, before its font is known.  A `style()` condition is made into a tree
when the rule is read (`not`, `and`, `or` and parentheses over queries), so a
query that cannot be read leaves the whole condition unknown.  A range query
(`style(10px < --gap <= 2em)`) compares the numbers its sides compute to on the
container, of one type on both sides of each comparison; `attr()` in a
container condition reads the container's attribute.
