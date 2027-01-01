// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Selecting with the pointer (page/selecting.c): the engine gives the point of the document a press or a drag of the main
  // button is at.  A press fires selectstart and puts the caret there, which a drag then extends from; a second press selects
  // the word there and a third the paragraph (selection-modify.js), and a drag then extends by those; an element of
  // user-select all is taken whole; a press with shift extends from where the selection started.  What the drag started with
  // is kept as a live range, and the drag goes on only while the selection's ends are those it made (a script that moves
  // them ends it; one that sets the same ends again, with another range, does not).  A selection made in a shadow tree stays
  // in that tree: a drag that leaves it stops at its start or end, or at the start or end of the host edited.
  if (typeof g.Range === 'function' && typeof g.Node === 'function' && typeof g.ShadowRoot === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var AR = g.AbstractRange.prototype, R = g.Range.prototype;
    var START_NODE = getter(AR, 'startContainer'), START_OFFSET = getter(AR, 'startOffset'), END_NODE = getter(AR, 'endContainer'),
        END_OFFSET = getter(AR, 'endOffset'), COLLAPSED = getter(AR, 'collapsed');
    var SET_START = UNCURRY(R.setStart), SET_END = UNCURRY(R.setEnd), COMPARE_POINT = UNCURRY(R.comparePoint),
        CREATE_RANGE = UNCURRY(g.Document.prototype.createRange), ROOT = UNCURRY(g.Node.prototype.getRootNode),
        PREVIOUS = getter(g.Node.prototype, 'previousSibling'), LAST = getter(g.Node.prototype, 'lastChild'),
        HOST = getter(g.ShadowRoot.prototype, 'host'), COMPARE_POSITION = UNCURRY(g.Node.prototype.compareDocumentPosition),
        COMPOSED = { __proto__: null, composed: true };
    // What the drag started with (a collapsed range for a caret), what it extends by (0 places, 2 words, 4 paragraphs), the
    // ends of the selection the pointer last made, and the unit the drag reached last (a live range, or null).
    var base = null, unit = 0, made = null, reach = null;
    // Where a drop would land, as a live range so that a deletion before it moves it along (null: none).
    var dropAt = null;
    // What a drag took from the selection here, as a live range so that the page's changes move it along (null: none).
    var dragged = null;
    // Whether a node is still in the document, in its own tree or in one of its shadow trees.
    function connected(node) { return ROOT(node, COMPOSED) === g.document; }
    // Whether a node is in the tree root or in a shadow tree inside it.
    function within(node, root) {
      var own = ROOT(node);
      while (own !== root) {
        if (NODE_KIND(own) !== 11) return false;
        own = ROOT(HOST(own));
      }
      return true;
    }
    function unchanged(doc) {
      var now = SELECTION.points(doc);
      return !!now && !!made && SELECTION.same(now, made);
    }
    // A new range of [start node, offset, end node, offset].
    function rangeOf(s) {
      var r = CREATE_RANGE(g.document);
      SET_START(r, s[0], s[1]);
      SET_END(r, s[2], s[3]);
      return r;
    }
    function collapsedAt(node, offset) { return rangeOf([node, offset, node, offset]); }
    // What the pointer at a point selects: the unit there (with the node under it, hit, an element of user-select all), else
    // the point alone.  A point outside() moved stays alone: a unit at the point given would be beyond what stopped it.
    function spanAt(doc, node, offset, at, size, hit) {
      var s = null;
      if (at[0] === node && at[1] === offset && SELECTION.unit) s = SELECTION.unit(doc, node, offset, size, hit);
      return s || [at[0], at[1], at[0], at[1]];
    }
    // Extends the selection from what it started with to a span, keeping all of the start and taking an element of user-select
    // all whole.
    function extendTo(doc, s) {
      if (SELECTION.atomic) s = SELECTION.atomic(doc, s);
      if (COMPARE_POINT(base, s[0], s[1]) < 0) SELECTION.span(doc, END_NODE(base), END_OFFSET(base), s[0], s[1]);
      else if (COMPARE_POINT(base, s[2], s[3]) > 0) SELECTION.span(doc, START_NODE(base), START_OFFSET(base), s[2], s[3]);
      else SELECTION.span(doc, START_NODE(base), START_OFFSET(base), END_NODE(base), END_OFFSET(base));
      made = SELECTION.points(doc);
    }
    function element(node) { return NODE_KIND(node) === 1 ? node : NODE_PARENT(node); }
    function holds(ancestor, node) {
      for (; node; node = NODE_PARENT(node)) if (node === ancestor) return true;
      return false;
    }
    function indexOf(node) {
      var index = 0, p;
      for (p = PREVIOUS(node); p; p = PREVIOUS(p)) index++;
      return index;
    }
    // An island is an element not edited right in the edited content of an editing host (a chip, a mention): the outermost one
    // around a node, in the host given (null when the node is outside the host or in none of its islands), or in any host.
    function islandIn(node, host) {
      var e, found = null;
      for (e = element(node); e && e !== host; e = NODE_PARENT(e))
        if (!SELECTION.host(e) && SELECTION.host(NODE_PARENT(e)) === host) found = e;
      return e ? found : null;
    }
    function islandOf(node) {
      var e, parent, found = null;
      for (e = element(node); e; e = NODE_PARENT(e)) {
        parent = NODE_PARENT(e);
        if (parent && !SELECTION.host(e) && SELECTION.host(parent)) found = { island: e, host: SELECTION.host(parent) };
      }
      return found;
    }
    // The point where the pointer may select: a drag that left the tree it started in (from's) stops at the start or end of
    // that tree, or of the host edited there, and one into a shadow tree inside it stops before or after the shadow host; a
    // drag that began in an island of a host stops at the island's start or end elsewhere in the host; one that began in a
    // host's edited content stops at the host's start or end outside it, and before or after an island in it; and an editing
    // host the node from is not in stops before the host.  Before or after is by where the start (of the range start) is.
    // Null for none in the document.
    function outside(node, offset, from, start) {
      var stop = null, n = node, own = ROOT(from), a, root, host, fromHost, held, box, parent, index;
      if (!within(n, own)) {
        // The pointer left the tree the drag is in.  from and the point are taken up to hosts in one tree, to tell whether
        // the point is before from or after it.
        box = SELECTION.host(from) || own;
        for (a = from; !within(n, ROOT(a)); a = HOST(ROOT(a))) if (NODE_KIND(ROOT(a)) !== 11) return null;
        while (ROOT(n) !== ROOT(a)) n = HOST(ROOT(n));
        return COMPARE_POSITION(a, n) & 2 ? [box, 0] : [box, LAST(box) ? indexOf(LAST(box)) + 1 : 0];
      }
      for (root = ROOT(n); root !== own; root = ROOT(n)) {
        n = HOST(root);
        stop = n;
      }
      fromHost = SELECTION.host(from);
      held = fromHost ? null : islandOf(from);
      box = held && holds(held.host, n) && !holds(held.island, n) ? held.island : null;
      if (fromHost && !holds(fromHost, n)) box = fromHost;
      if (box) {
        if (COMPARE_POINT(start, n, stop ? 0 : offset) < 0) return [box, 0];
        return [box, LAST(box) ? indexOf(LAST(box)) + 1 : 0];
      }
      host = SELECTION.host(n);
      if (fromHost && holds(fromHost, n) && islandIn(n, fromHost)) stop = islandIn(n, fromHost);
      else if (host && host !== fromHost) stop = host;
      if (!stop) return [node, offset];
      parent = NODE_PARENT(stop);
      index = indexOf(stop);
      return COMPARE_POINT(start, parent, index) >= 0 ? [parent, index] : [parent, index + 1];
    }
    // Whether a point is inside a range of text; a point of another tree is not (comparePoint takes only the range's).
    function inside(range, at) {
      if (!range || COLLAPSED(range) || ROOT(START_NODE(range)) !== ROOT(at[0]) || COMPARE_POINT(range, at[0], at[1]) !== 0) return false;
      return at[0] !== END_NODE(range) || at[1] !== END_OFFSET(range);
    }
    // Whether a unit kept as a range still answers for a point: a word not at its end, a paragraph at either.
    function covers(range, at) {
      if (!range || COLLAPSED(range) || ROOT(START_NODE(range)) !== ROOT(at[0])) return false;
      return unit === 4 ? COMPARE_POINT(range, at[0], at[1]) === 0 : inside(range, at);
    }
    // how: 8 begins at the point (with 1, a press with shift: extends from what the selection started with; with 2 or 4, the
    // word or the paragraph there; with 16, a point inside the selection keeps it), 1 extends to it from the start, 32 is the
    // release of a press that kept the selection, 64 asks whether the point is still inside it (nothing changes).  For a drop, 128
    // keeps the point as where it would land (with 8192, 1 when it is inside what the drag took; nothing changes), 256 puts the
    // caret there and 512 selects from there to the selection's end, 1024 asks whether the point is in the selection, whoever
    // made it (nothing changes; 2 when it is), 2048 keeps the selection as what a drag takes and 4096 selects that again and
    // forgets it (1 when nothing of it is left).  The answer: 0 done, 1 refused (selectstart canceled, or nothing to
    // select), 2 the selection kept.
    SELECTION.pointer = function (node, offset, hit, how) {
      var doc = g.document, at, range, from, extend, kept, keptUnit, s, held;
      // A refused press with shift leaves what the one before started; a refused plain press leaves nothing, so that no drag
      // extends from it.
      function refused() {
        if (extend) { base = kept; unit = keptUnit; }
        return 1;
      }
      // Whether the point is in the selection, whoever made it.
      if (how & 1024) return inside(SELECTION.range(doc), [node, offset]) ? 2 : 1;
      // What a drag takes: the selection kept as it is now, then selected again for a move to take out.
      if (how & 2048) {
        s = SELECTION.points(doc);
        dragged = s ? rangeOf(s) : null;
        return dragged ? 0 : 1;
      }
      if (how & 4096) {
        range = dragged;
        dragged = null;
        if (!range || COLLAPSED(range) || !connected(START_NODE(range))) return 1;
        SELECTION.span(doc, START_NODE(range), START_OFFSET(range), END_NODE(range), END_OFFSET(range));
        return 0;
      }
      // The point of a drop: kept, then the caret there, then what the drop put in selected.
      if (how & 128) {
        dropAt = collapsedAt(node, offset);
        return (how & 8192) && inside(dragged, [node, offset]) ? 1 : 0;
      }
      if (how & 256) {
        if (!dropAt || !connected(START_NODE(dropAt))) return 1;
        SELECTION.put(doc, START_NODE(dropAt), START_OFFSET(dropAt));
        return 0;
      }
      if (how & 512) {
        range = dropAt;
        dropAt = null;
        s = SELECTION.points(doc);
        if (!range || !s || !connected(START_NODE(range)) || ROOT(START_NODE(range)) !== ROOT(s[2])) return 1;
        if (COMPARE_POINT(range, s[2], s[3]) > 0) SELECTION.span(doc, START_NODE(range), START_OFFSET(range), s[2], s[3]);
        return 0;
      }
      // Whether the point is still inside the selection the pointer left, which changes nothing: a drag of it may then begin.
      if (how & 64) {
        at = unchanged(doc) && outside(node, offset, hit, collapsedAt(hit, 0));
        return at && inside(SELECTION.range(doc), at) ? 2 : 1;
      }
      if (how & 8) {
        reach = null;
        kept = base;
        keptUnit = unit;
        extend = false;
        if (how & 1) {
          // Shift extends from the start of the drag or press that made the selection, else from its anchor.
          if (!base || !unchanged(doc) || !connected(START_NODE(base))) {
            from = SELECTION.anchor(doc);
            base = from && collapsedAt(from[0], from[1]);
            unit = 0;
          }
          extend = !!base;
        }
        if (!extend) base = null;
        if (!extend || (how & 6)) unit = how & 6;
        at = extend ? outside(node, offset, START_NODE(base), base) : outside(node, offset, hit, collapsedAt(hit, 0));
        if (!at) return refused();
        range = SELECTION.range(doc);
        if ((how & 16) && inside(range, at)) { made = SELECTION.points(doc); return 2; }
        if (!native.fire(hit, new SAFE_EVENT('selectstart', { __proto__: null, bubbles: true, cancelable: true }), 'selectstart')) return refused();
        // The listeners may have changed the page: the point must still be in the document.
        if (!connected(at[0]) || (extend && !connected(START_NODE(base)))) return refused();
        try {
          if (extend) {
            extendTo(doc, spanAt(doc, node, offset, at, unit, hit));
          } else {
            s = spanAt(doc, node, offset, at, unit, hit);
            SELECTION.span(doc, s[0], s[1], s[2], s[3]);
            made = SELECTION.points(doc);
            if (made) base = rangeOf(s);
          }
        } catch (e) { return refused(); }
        if (!made) return refused();
        return 0;
      }
      if (how & 32) {
        // Emptied, or a caret in the host pressed; a selection the click's listeners put instead stays.
        if (!unchanged(doc)) return 1;
        at = outside(node, offset, hit, collapsedAt(hit, 0));
        if (at && SELECTION.host(hit)) SELECTION.put(doc, at[0], at[1]);
        else SELECTION.put(doc, null, 0);
        return 0;
      }
      if (!base || !unchanged(doc) || !connected(START_NODE(base))) return 1;
      at = outside(node, offset, START_NODE(base), base);
      if (!at) return 0;
      // A move within the unit the drag started with or reached last finds no unit anew.
      held = unit && covers(base, at) ? base : unit && covers(reach, at) ? reach : null;
      if (held) {
        s = [START_NODE(held), START_OFFSET(held), END_NODE(held), END_OFFSET(held)];
      } else {
        s = spanAt(doc, node, offset, at, unit, null);
        reach = unit ? rangeOf(s) : null;
      }
      extendTo(doc, s);
      return 0;
    };
  })();
