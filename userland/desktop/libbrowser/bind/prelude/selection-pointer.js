// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Selecting with the pointer (page/selecting.c): the engine gives the point of the document a press or a drag of the main
  // button is at.  A press fires selectstart and puts the caret there, which a drag then extends from.  Where the drag
  // started is kept as a live range, and the drag goes on only while the selection's ends are those it made (a script that
  // moves them ends it; one that sets the same ends again, with another range, does not).
  if (typeof g.Range === 'function' && typeof g.Node === 'function' && typeof g.ShadowRoot === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var AR = g.AbstractRange.prototype, R = g.Range.prototype;
    var START_NODE = getter(AR, 'startContainer'), START_OFFSET = getter(AR, 'startOffset'), END_NODE = getter(AR, 'endContainer'),
        END_OFFSET = getter(AR, 'endOffset'), COLLAPSED = getter(AR, 'collapsed');
    var SET_START = UNCURRY(R.setStart), COLLAPSE = UNCURRY(R.collapse), COMPARE_POINT = UNCURRY(R.comparePoint),
        CREATE_RANGE = UNCURRY(g.Document.prototype.createRange), ROOT = UNCURRY(g.Node.prototype.getRootNode),
        PREVIOUS = getter(g.Node.prototype, 'previousSibling'), LAST = getter(g.Node.prototype, 'lastChild'),
        HOST = getter(g.ShadowRoot.prototype, 'host');
    // Where the drag started, and the ends of the selection the pointer last made.
    var base = null, made = null;
    function unchanged(doc) {
      var now = SELECTION.points(doc);
      return !!now && !!made && SELECTION.same(now, made);
    }
    function collapsedAt(node, offset) {
      var r = CREATE_RANGE(g.document);
      SET_START(r, node, offset);
      COLLAPSE(r, true);
      return r;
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
    // The point where the pointer may select: a shadow tree stops at its host; a drag that began in an island of a host stops
    // at the island's start or end elsewhere in the host; one that began in a host's edited content stops before or after an
    // island in it; and an editing host the node from is not in stops before the host.  Before or after is by where the
    // start (of the range start) is.  Null for none in the document.
    function outside(node, offset, from, start) {
      var doc = g.document, stop = null, n = node, root, host, fromHost, held, parent, index;
      for (root = ROOT(n); root !== doc; root = ROOT(n)) {
        if (NODE_KIND(root) !== 11) return null;
        n = HOST(root);
        stop = n;
      }
      fromHost = SELECTION.host(from);
      held = fromHost ? null : islandOf(from);
      if (held && holds(held.host, n) && !holds(held.island, n)) {
        if (COMPARE_POINT(start, n, stop ? 0 : offset) < 0) return [held.island, 0];
        return [held.island, LAST(held.island) ? indexOf(LAST(held.island)) + 1 : 0];
      }
      host = SELECTION.host(n);
      if (fromHost && holds(fromHost, n) && islandIn(n, fromHost)) stop = islandIn(n, fromHost);
      else if (host && host !== fromHost) stop = host;
      if (!stop) return [node, offset];
      parent = NODE_PARENT(stop);
      index = indexOf(stop);
      return COMPARE_POINT(start, parent, index) >= 0 ? [parent, index] : [parent, index + 1];
    }
    // Whether a point is inside a range of text.
    function inside(range, at) {
      if (!range || COLLAPSED(range) || COMPARE_POINT(range, at[0], at[1]) !== 0) return false;
      return at[0] !== END_NODE(range) || at[1] !== END_OFFSET(range);
    }
    // how: 8 begins at the point (with 16, a press: a point inside the selection keeps it), 1 extends to it from the start,
    // 32 is the release of a press that kept the selection.  The answer: 0 done, 1 refused (selectstart canceled, or nothing
    // to select), 2 the selection kept.
    SELECTION.pointer = function (node, offset, hit, how) {
      var doc = g.document, at, range;
      if (how & 8) {
        base = null;
        at = outside(node, offset, hit, collapsedAt(hit, 0));
        if (!at) return 1;
        range = SELECTION.range(doc);
        if ((how & 16) && inside(range, at)) { made = SELECTION.points(doc); return 2; }
        if (!native.fire(hit, new SAFE_EVENT('selectstart', { __proto__: null, bubbles: true, cancelable: true, composed: true }), 'selectstart')) return 1;
        // The listeners may have changed the page: the point must still be in the document.
        if (ROOT(at[0]) !== doc) return 1;
        try { SELECTION.put(doc, at[0], at[1]); } catch (e) { return 1; }
        made = SELECTION.points(doc);
        if (!made) return 1;
        base = collapsedAt(at[0], at[1]);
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
      if (!base || !unchanged(doc) || ROOT(START_NODE(base)) !== doc) return 1;
      at = outside(node, offset, START_NODE(base), base);
      if (!at) return 0;
      SELECTION.span(doc, START_NODE(base), START_OFFSET(base), at[0], at[1]);
      made = SELECTION.points(doc);
      return 0;
    };
  })();
