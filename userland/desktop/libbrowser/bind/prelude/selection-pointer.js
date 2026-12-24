// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Selecting with the pointer (page/selecting.c): the engine gives the point of the document a press or a drag of the main
  // button is at.  A press fires selectstart and puts the caret there, which a drag then extends from.  Where the drag
  // started is kept as a live range, and the drag goes on only while the selection is the one it made (a script that puts
  // another ends it).
  if (typeof g.Range === 'function' && typeof g.Node === 'function' && typeof g.ShadowRoot === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var AR = g.AbstractRange.prototype, R = g.Range.prototype;
    var START_NODE = getter(AR, 'startContainer'), START_OFFSET = getter(AR, 'startOffset'), END_NODE = getter(AR, 'endContainer'),
        END_OFFSET = getter(AR, 'endOffset'), COLLAPSED = getter(AR, 'collapsed');
    var SET_START = UNCURRY(R.setStart), COLLAPSE = UNCURRY(R.collapse), COMPARE_POINT = UNCURRY(R.comparePoint),
        CREATE_RANGE = UNCURRY(g.Document.prototype.createRange), ROOT = UNCURRY(g.Node.prototype.getRootNode),
        PREVIOUS = getter(g.Node.prototype, 'previousSibling'), HOST = getter(g.ShadowRoot.prototype, 'host');
    // Where the drag started, and the range the pointer last selected.
    var base = null, made = null;
    function collapsedAt(node, offset) {
      var r = CREATE_RANGE(g.document);
      SET_START(r, node, offset);
      COLLAPSE(r, true);
      return r;
    }
    // The point where the pointer may select: a shadow tree stops at its host, and an editing host the node from is not in
    // stops before the host, or after it when the start (of the range start) comes after it.  Null for none in the document.
    function outside(node, offset, from, start) {
      var doc = g.document, stop = null, n = node, root, host, parent, index = 0, p;
      for (root = ROOT(n); root !== doc; root = ROOT(n)) {
        if (NODE_KIND(root) !== 11) return null;
        n = HOST(root);
        stop = n;
      }
      host = SELECTION.host(n);
      if (host && host !== SELECTION.host(from)) stop = host;
      if (!stop) return [node, offset];
      parent = NODE_PARENT(stop);
      for (p = PREVIOUS(stop); p; p = PREVIOUS(p)) index++;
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
        if ((how & 16) && inside(range, at)) { made = range; return 2; }
        if (!native.fire(hit, new SAFE_EVENT('selectstart', { __proto__: null, bubbles: true, cancelable: true, composed: true }), 'selectstart')) return 1;
        // The listeners may have changed the page: the point must still be in the document.
        if (ROOT(at[0]) !== doc) return 1;
        try { SELECTION.put(doc, at[0], at[1]); } catch (e) { return 1; }
        range = SELECTION.range(doc);
        if (!range) return 1;
        base = collapsedAt(at[0], at[1]);
        made = range;
        return 0;
      }
      if (how & 32) {
        // Emptied, or a caret in the host pressed; a selection the click's listeners put instead stays.
        if (SELECTION.range(doc) !== made) return 1;
        at = outside(node, offset, hit, collapsedAt(hit, 0));
        if (at && SELECTION.host(hit)) SELECTION.put(doc, at[0], at[1]);
        else SELECTION.put(doc, null, 0);
        return 0;
      }
      if (!base || SELECTION.range(doc) !== made || ROOT(START_NODE(base)) !== doc) return 1;
      at = outside(node, offset, START_NODE(base), base);
      if (!at) return 0;
      SELECTION.span(doc, START_NODE(base), START_OFFSET(base), at[0], at[1]);
      made = SELECTION.range(doc);
      return 0;
    };
  })();
