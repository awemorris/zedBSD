# The browser's scroll-driven animations

For anyone about to change animations that run along a scroll, `scroll()`, `view()` or their names. Paths are relative
to `userland/desktop/libbrowser/`.

## What a page sees

CSS animations take their time from a scroll with `animation-timeline` (`scroll()`, `view()`, or a name given by
`scroll-timeline` or `view-timeline`, widened by `timeline-scope`) and `animation-range`; scripts use `ScrollTimeline`,
`ViewTimeline`, `animation.timeline` and `rangeStart`. The properties and the classes are known unless
`BROWSER_SCROLL_TIMELINE=off` is set. A timeline is inactive (its time is null) without a box, a scroll container or an
element that gives the name; a `scroll()` timeline also on an axis with no overflow. A view timeline's points are
taken from where the subject is placed; transforms and relative offsets of the subject do not move them, but the
sticky boxes between the subject and its scroller do: a point stands at the scroll that brings the subject to its line,
the first such scroll where the subject enters and the last where it leaves.

## Where it lives

- `css/timeline.c`: the values, the named ranges of a view timeline, the switch.
- `css/motion.c`: a clock on a timeline counts in percent of it (100 seconds are 100 percent); it keeps the sample.
- `page/timeline.c`: finding the scroller and the subject on a layout, names, measuring; `layout/sticky.c` gives a
  sticky box's limits.
- `bind/prelude/animation.js`: the classes, script animations on a timeline; a CSS animation's time stays in C.

## The two places a sample is taken

Once before the frame's callbacks (`bind/timer.c`, `page_timeline_tick`), without laying out: only the scroll is read,
and the points of the layout before are kept. Again after a layout (`page_timelines_settle`), for timelines not
measured yet or whose range or activity changed; if a style changes, one more layout is made and no third one. So an
animation that changes the size of what it scrolls settles on the next frame. The points are measured only when the
layout is another one; a scroll alone costs one addition and division for each clock. A scroll the drawing shows ahead
of the script thread leaves the animation up to one frame behind it.

## Drawing the new values

Boxes whose transform alone changed keep the page's display list: the scene is made again with new maps for their groups
(`page_paint_reframe`), for up to `PAGE_MOVED_MAX` of them. A box that changed otherwise (an opacity, a color) has the run
of the list around its stacking context painted again, for up to `PAGE_REPAINT_MAX` of them. Past either the page is
painted whole at each step. Boxes that stay with the viewport are moved by the drawing and keep the list too, but for the
pages whose list says its pins cannot move it (`page_paint_follows`); `BROWSER_PAINT_FOLLOW=off` paints the page whole
at each scroll that moves such a box, for comparing.

## A page that uses none of it

The window counts its clocks on progress timelines and its scripts' timelines (`bind_window.timelines`). While the
count is 0, each hook above returns after looking at that one number.

## Owners and lifetime

A CSS animation's timeline state (`struct css_timeline_state`) belongs to its clock and dies with it; the source and the
subject are plain element pointers, dropped with their subtree and found again on each new layout. The JS timeline
objects hold their source and subject strongly; the window's list of the live ones is weak, and C keeps no pointer to
them.

## Finding a name

The names are gathered of a layout once, when the first one is asked for, by walking the box tree. From the element up,
a box that gives the name or holds it in `timeline-scope` answers; under a `timeline-scope` it is the last element in
tree order that gives it. An element with both a scroll and a view timeline of one name answers with the scroll one.

## Measuring speed

Scroll a page of many rows with `BROWSER_STATS=1` and the autopilot's `pad` commands, and compare `paint.us`,
`style.us`, `layout.count` and `commit.count` before and after, alternating the builds and comparing medians.
`timeline.walk.count` counts the walks that gather names.
