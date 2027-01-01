# The browser's scrolls that move by themselves

For anyone about to change how the browser engine scrolls. Paths are relative to `userland/desktop/libbrowser/`.

## Who holds the place

The page holds its own scroll in `struct page` (device pixels); an element holds its own (`struct dom_element`, its own
pixels). The view takes the page's place when a script moved it. The person's scrolls (wheel, keys, scrollbar, a
selection's drag, the program's placement) all go through `page_set_scroll(..., user = 1)`.

## Which scroller a person's scroll moves

`page_scroll_find` (`page/frame-load.c`) walks from a node through the elements around it, then its document, then what
is around the frame, and takes the first scroller that can move that way; when none can, the page's own scroll is next.
A scroller whose `overscroll-behavior` is `contain` or `none` on the axis of the scroll ends the walk even at its end
(`state.kept`), and the root element's does so for a frame's document. A wheel and a key then move nothing. A gesture of
fingers or a touch pad belongs to that scroller (`state.keeper`, `BROWSER_SCROLL_TARGET_INNER`): it stays at its end and
follows a move back. `BROWSER_SCROLL_TARGET_HELD` does not keep the page still, since the program moves the page for it.

Turns of the wheel go on with the scroller the first of them moved (`page->wheel_latch`, `input_wheel_scroll` in
`page/input.c`), also at its end, until none came for 500 ms or the pointer is more than 10 CSS pixels from where the first
was; the page's own document there stands for the page's scroll. A frame of another agent keeps its own.

## What a page hears of a touch pad

A touch pad's gesture (`browser_view_scroll_begin_pad`) is a wheel to the page. Its first move is a `wheel` event the
page may stop; the moves after it, and the glide's, are `wheel` events it only hears of. Where the page stopped the
first one (a map's, an editor's canvas), or where nothing scrolls, the gesture has no scroller: its answer is an inner
scroller of a wide range, and each of its moves is a whole turn of the wheel, which the page may use (`page->pad_turns`).
The shell flings that answer as any inner scroller, so the page gets the glide too. What was told ahead of its move
(`page->pad_told_x`, `pad_told_y`) is not told twice. A finger on the screen makes no `wheel` event.

A key starts that walk at the focused element, whatever it is (a form control's own keys never come here), or while
nothing has the focus at what was pressed last (`input_scroll_start`, `page/input.c`).

## A scroll under way

`struct page_scroll_motion` (`page/scroll-motion.c`) is one scroller moving: an element, or the document node, whose
places are CSS pixels so that a zoom of the page on the way still ends at the same place. The rendering update steps
every motion by the page's clock before it sends the scroll events and runs `requestAnimationFrame`, so scripts see one
place in a frame. A step lays nothing out: it is held in the range of the layout there is.

A script's scroll is made by `bind/geometry.c`. What the call names (`smooth` or `instant`) wins; a call that names
nothing takes the scroller's `scroll-behavior`, and the page's own takes the root element's, not the body's. The caret
and the search in the page scroll at once. A frame's document (an iframe's) scrolls at once. A page no one sees jumps.

## The fingers' scroll and the frames

A finger's drag, a touch pad's and the wheel's scroll and the glide after them are the shell's
(`userland/desktop/browser/shell/touch.c`): the page's place is a function of time, and the window's thread places it
(`shell_touch_round`, `browser_view_scroll_to`). It is placed once for each frame. Just before the drawing thread draws
one, it asks the window's thread for the scroll (`shell_render_scroll_ask`) and waits at most 4 ms for the page's frame
with it, so a frame shows the place of its own time. The main loop also wakes at each frame the page commits; those wakes
run no round (`struct shell_touch_pace`), or each round would bring the next one and the page would be painted thousands
of times a second. An input, and an answer of the page or the view that the fingers wait for, still have their round at
once, and a glide whose frames are not drawn goes on by the clock.

## The thumb that shows the place

A scroller the person moves shows where it is for a second after the last move: a thin round thumb at its edge, over the
content, that takes no room (`page->scroll_shown`, `page/input.c`). An element's and an iframe's are items of the display
list, which their scroll paints again. The page's own is not in the list, since the page's scroll paints nothing: each
committed frame says whether it shows (`view_commit.scroll_mark`), the drawing thread works out its rectangle from the scroll
it draws at (`view_render_mark`, `page_scroll_mark_place`) and draws it over the page (`paint_software_over`,
`paint_gpu_over`). A frame drawn at a scroll the page has not heard of yet has it too. When its time ends the same scene is
committed without it. A page the person cannot scroll, or whose root asks for `scrollbar-width: none`, has none.

## What stops and what goes on

- A scroll made at once, a person's input that moves the page, and a finger's gesture on it stop the motion where the
  page is.
- A reveal that has nothing to move (`focus()` of a box in view) leaves the motion going.
- A layout that moves the page with its content (scroll anchoring) moves the motion's start and end by as much; one that
  holds the place in a shorter document is a step of the motion. Neither sends a `scrollend` of its own, and snapping
  waits until the motion ends.
- A URL's fragment is scrolled to again at the load while the page still goes where the first scroll sent it.

## Text a URL names (text fragments)

The part of a fragment after `:~:` never reaches the document's URL; the window keeps it (`bind/text-target.c`), with
what may be done with it: a scroll and marks, marks alone, or nothing. One refused is never looked for, so that no page
can tell whether its text is there.

A load from the address field or with a user's activation may scroll (within the draft's limits). A document whose own
load had such an activation, and had no directive to use it up, hands it on once to the next navigation it starts, so
that a page that forwards with a script or a `Refresh` still arrives at the text. A step of the history and a reload
mark the text of their entry (only a directive that was allowed is kept in an entry) and leave the place to the history.
`Document-Policy: force-load-at-top` makes the load set the target and the marks without scrolling to a fragment, to the
text or to the place of the history.

`page/text-directive.c` collects the document's text by walking the flat tree with each element's style and no layout
(a block parts the text; `display: none`, replaced content and controls are skipped; closed `details` and
`hidden=until-found` are searched), folds it as find in the page does, and matches each term once. Words are those of
UAX #29, but a run of ideographs or of hiragana parts between any two characters. In a term a hyphen is a character
like another; only one that ends the first term (a prefix) or begins the last (a suffix) is special.

It is looked for:

- after `DOMContentLoaded`: when nothing is found, nothing else is scrolled to yet;
- before the window's load: found before, it is scrolled to again while the scroll has not moved; not found, it is
  looked for once more and else the element the fragment names is shown (a frame's document looks once). A URL whose
  fragment was only a directive names no element: nothing moves, also not to the top;
- at a navigation within the document. While the parser still adds to it, nothing hidden is opened.

The scroll makes the element around the first place the target, opens what hides it, puts the text in the middle (at
the top when it is taller than the view) and moves Tab's starting point there without focusing anything. The places are kept as live Ranges, which
no script sees, painted over the custom highlights and under the selection as `::target-text` gives them (black on a
pale purple by default). They stay while the reader is at the place: they go when the document is left, at a navigation
to a place within it (a fragment navigation, to the same `#id` again too, and a traversal to such an entry), when
another directive is put to it, at `pushState()`/`replaceState()` to a URL that differs in more than its fragment, or
when their text is removed; not by a click, a scroll, a key or time. A `pushState()`/`replaceState()` made while the
document still loads does not drop a directive that has yet to be put to it: a page that tidies its URL is still
scrolled and marked.

## Where this browser differs from Chromium

- A person's input stops a smooth scroll; it is not taken up again.
- A scroll made at once during a smooth scroll stays where it put the page.
