// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Editing an editing host (contenteditable): what a key or an input method's commit reaches and changes in the DOM, and
  // StaticRange, the target of an edit.  The engine fires beforeinput, textInput and input around the change (page/editing.c);
  // this part says what an edit reaches and makes it, with the built-ins taken before any script of the page ran.
  if (typeof g.Range === 'function' && typeof g.AbstractRange === 'function' && typeof g.Node === 'function' && typeof g.getComputedStyle === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var N = g.Node.prototype, R = g.Range.prototype, AR = g.AbstractRange.prototype, D = g.Document.prototype, CD = g.CharacterData.prototype;
    var KIND = getter(N, 'nodeType'), PARENT = getter(N, 'parentNode'), FIRST = getter(N, 'firstChild'), LAST = getter(N, 'lastChild'),
        NEXT = getter(N, 'nextSibling'), PREVIOUS = getter(N, 'previousSibling');
    var INSERT_BEFORE = UNCURRY(N.insertBefore), REMOVE_CHILD = UNCURRY(N.removeChild);
    var DATA = getter(CD, 'data'), INSERT_DATA = UNCURRY(CD.insertData), REPLACE_DATA = UNCURRY(CD.replaceData);
    var NAME = getter(g.Element.prototype, 'localName');
    var CREATE_TEXT = UNCURRY(D.createTextNode), CREATE_ELEMENT = UNCURRY(D.createElement), CREATE_RANGE = UNCURRY(D.createRange),
        SET_START = UNCURRY(R.setStart), SET_END = UNCURRY(R.setEnd), DELETE_CONTENTS = UNCURRY(R.deleteContents),
        START_NODE = getter(AR, 'startContainer'), START_OFFSET = getter(AR, 'startOffset');
    var STYLE = g.getComputedStyle;
    // The edits and the moves of the engine (BIND_EDIT_* and BIND_CARET_*) and what it asks (the target, the change, the move).
    var INSERT = 0, BACKWARD = 1, FORWARD = 2, LEFT = 0, RIGHT = 1, HOME = 2;
    var TARGET = 0, APPLY = 1;
    // The displays whose boxes an edit does not reach across (joining the blocks is not done).
    var BLOCKS = { __proto__: null, 'block': 1, 'flex': 1, 'grid': 1, 'list-item': 1, 'table': 1, 'table-caption': 1, 'table-cell': 1, 'table-row': 1, 'flow-root': 1, '-webkit-box': 1 };
    // The elements deleted whole, as one character is.
    var UNITS = { __proto__: null, 'br': 1, 'img': 1, 'input': 1, 'textarea': 1, 'select': 1, 'button': 1, 'video': 1, 'audio': 1, 'canvas': 1, 'iframe': 1, 'svg': 1, 'progress': 1, 'meter': 1, 'hr': 1 };
    // A character with what joins it (marks, joiners, variation selectors, skin tones and tags), and the white space of a run.
    var CLUSTER = /\r\n|[^](?:[\p{M}\u200C\uFE00-\uFE0F\u{1F3FB}-\u{1F3FF}\u{E0020}-\u{E007F}\u{E0100}-\u{E01EF}]|\u200D[^])*/gu;
    var SPACE = /^[ \u00A0]$/, BLANK = /^[ \t\n\r\f]*$/, KEPT = /^pre|^break/, NBSP = '\u00A0';
    // The most characters looked at for one character's joiners.
    var WINDOW = 64;

    // StaticRange, a range that is not kept up with the document.
    var ENDS = new SAFE_WEAK_MAP();
    function StaticRange(init = undefined) {
      if (new.target === undefined) throw new SAFE_TYPE_ERROR("Failed to construct 'StaticRange': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      if (init === null || typeof init !== 'object' || init.startContainer === undefined || init.startOffset === undefined || init.endContainer === undefined || init.endOffset === undefined)
        throw new SAFE_TYPE_ERROR("Failed to construct 'StaticRange': the range's four members are required.");
      KIND(init.startContainer);
      KIND(init.endContainer);
      WEAK_MAP_SET(ENDS, this, [init.startContainer, init.startOffset >>> 0, init.endContainer, init.endOffset >>> 0]);
    }
    OBJECT_SET_PROTOTYPE_OF(StaticRange.prototype, AR);
    function end(self) {
      var e = WEAK_MAP_GET(ENDS, self);
      if (!e) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return e;
    }
    function accessor(name, f) {
      REFLECT_DEFINE_PROPERTY(StaticRange.prototype, name, { __proto__: null, get: f, configurable: true, enumerable: true });
    }
    accessor('startContainer', function () { return end(this)[0]; });
    accessor('startOffset', function () { return end(this)[1]; });
    accessor('endContainer', function () { return end(this)[2]; });
    accessor('endOffset', function () { return end(this)[3]; });
    accessor('collapsed', function () { var e = end(this); return e[0] === e[2] && e[1] === e[3]; });
    tag(StaticRange, 'StaticRange');
    def(g, 'StaticRange', StaticRange);
    // A StaticRange of the four ends, made without looking at what a page put in the way.
    function staticRange(t) {
      var r = OBJECT_CREATE(StaticRange.prototype);
      WEAK_MAP_SET(ENDS, r, t);
      return r;
    }

    function isText(node) { var k = KIND(node); return k === 3 || k === 4; }
    function isElement(node) { return KIND(node) === 1; }
    function style(element) { return REFLECT_APPLY(STYLE, g, [element]); }
    function length(node) { return DATA(node).length; }
    function isBlock(node) { return isElement(node) && BLOCKS[style(node).display] === 1; }
    function isUnit(node) { return isElement(node) && UNITS[NAME(node)] === 1; }
    function isBreak(node) { return !!node && isElement(node) && NAME(node) === 'br'; }
    function index(node) {
      var i = 0;
      for (node = PREVIOUS(node); node; node = PREVIOUS(node)) i++;
      return i;
    }
    function childAt(node, offset) {
      var c, i;
      if (offset < 0) return null;
      for (c = FIRST(node), i = 0; c && i < offset; i++) c = NEXT(c);
      return c;
    }
    function within(host, node) {
      for (; node; node = PARENT(node)) if (node === host) return true;
      return false;
    }
    // Whether a boundary's container is edited by the host.
    function editableAt(host, node) {
      var e = isElement(node) ? node : PARENT(node);
      return !!e && within(host, e) && isEditable(e);
    }
    // Whether a text shows anything (white space alone may have collapsed to nothing).
    function drawn(node) {
      var data = DATA(node), list, i;
      if (!REGEXP_TEST(BLANK, data)) return true;
      list = native.textRects ? native.textRects(node, 0, data.length) : null;
      for (i = 0; list && i + 3 < list.length; i += 4) if (list[i + 2] > 0) return true;
      return false;
    }
    // What follows a node (precedes it) in its block, climbing out of inline elements only; null at the block's edge.
    function beside(host, node, forward) {
      var sibling;
      for (;;) {
        if (node === host || isBlock(node)) return null;
        sibling = forward ? NEXT(node) : PREVIOUS(node);
        if (sibling) return sibling;
        node = PARENT(node);
        if (!node) return null;
      }
    }
    // The first content after (before) a boundary without crossing a block's edge or entering what is not edited: a shown text,
    // or an element deleted whole; null for none.
    function adjacent(host, node, offset, forward) {
      var cur, child;
      if (isText(node)) {
        cur = beside(host, node, forward);
      } else {
        cur = childAt(node, forward ? offset : offset - 1);
        if (!cur) cur = beside(host, node, forward);
      }
      while (cur) {
        if (isText(cur)) {
          if (length(cur) > 0 && drawn(cur)) return cur;
          cur = beside(host, cur, forward);
          continue;
        }
        if (!isElement(cur) || style(cur).display === 'none') {
          cur = beside(host, cur, forward);
          continue;
        }
        if (isBlock(cur) || !isEditable(cur)) return null;
        if (isUnit(cur)) return cur;
        child = forward ? FIRST(cur) : LAST(cur);
        cur = child ? child : beside(host, cur, forward);
      }
      return null;
    }
    // The first child of a node from a child on (back) that is not text showing nothing.
    function shownFrom(child, forward) {
      while (child && isText(child) && !drawn(child)) child = forward ? NEXT(child) : PREVIOUS(child);
      return child;
    }
    // A caret between blocks, with no text beside it, is edited at the start (the end) of the text of the block after (before) it.
    function intoBlock(host, node, offset) {
      var forward = true, inner = node, c = shownFrom(childAt(node, offset), true);
      if (!c) {
        forward = false;
        c = shownFrom(childAt(node, offset - 1), false);
      }
      if (!c || !isBlock(c)) return [node, offset];
      while (c && isElement(c) && isEditable(c) && !isUnit(c)) {
        inner = c;
        c = shownFrom(forward ? FIRST(c) : LAST(c), forward);
      }
      if (c && isText(c)) return [c, forward ? 0 : length(c)];
      // A block with no text in it (its line break alone) takes the caret itself.
      return inner === node ? [node, offset] : [inner, 0];
    }
    // Where a caret at a boundary is edited: at the end of the text before it, when there is one, else at the start of the one
    // after, or in the block beside it.
    function canonical(host, node, offset) {
      var near;
      if (isText(node) && offset > 0) return [node, offset];
      near = adjacent(host, node, offset, false);
      if (near && isText(near)) return [near, length(near)];
      if (!isText(node)) {
        near = adjacent(host, node, offset, true);
        if (near && isText(near)) return [near, 0];
        if (!near) return intoBlock(host, node, offset);
      }
      return [node, offset];
    }
    // The ends of the character before (after) an offset of a text.
    function clusterBefore(data, offset) {
      var from = offset > WINDOW ? offset - WINDOW : 0, part = STRING_SLICE(data, from, offset), m, at = 0;
      CLUSTER.lastIndex = 0;
      while ((m = REGEXP_EXEC(CLUSTER, part)) !== null) at = m.index;
      return from + at;
    }
    function clusterAfter(data, offset) {
      var m;
      CLUSTER.lastIndex = 0;
      m = REGEXP_EXEC(CLUSTER, STRING_SLICE(data, offset, offset + WINDOW));
      return offset + (m ? m[0].length : 0);
    }
    // The range Backspace (Delete) takes from a caret; collapsed when there is nothing to take.
    function deletion(host, node, offset, forward) {
      var data, leaf, i, parent;
      if (isText(node) && (forward ? offset < length(node) : offset > 0)) {
        data = DATA(node);
        return forward ? [node, offset, node, clusterAfter(data, offset)] : [node, clusterBefore(data, offset), node, offset];
      }
      leaf = adjacent(host, node, offset, forward);
      if (leaf && isText(leaf)) {
        data = DATA(leaf);
        return forward ? [leaf, 0, leaf, clusterAfter(data, 0)] : [leaf, clusterBefore(data, data.length), leaf, data.length];
      }
      // A line break that ends its block holds its line open, so Delete leaves it.
      if (leaf && !(forward && isBreak(leaf) && !adjacent(host, PARENT(leaf), index(leaf) + 1, true))) {
        parent = PARENT(leaf);
        i = index(leaf);
        return [parent, i, parent, i + 1];
      }
      return [node, offset, node, offset];
    }
    // A range's ends moved into the text they stand beside, as the browsers report the target of a selection.
    function deep(t) {
      var child;
      while (isElement(t[0]) && (child = childAt(t[0], t[1])) && !isUnit(child) && (isText(child) || FIRST(child))) { t[0] = child; t[1] = 0; }
      while (isElement(t[2]) && (child = childAt(t[2], t[3] - 1)) && !isUnit(child) && (isText(child) || LAST(child))) {
        t[2] = child;
        t[3] = isText(child) ? length(child) : index(LAST(child)) + 1;
      }
      return t;
    }
    // The range an edit of the host reaches, [start, offset, end, offset]; null when the selection is not the host's.
    function plan(host, kind) {
      var points = SELECTION.points(g.document), at;
      // A focused host with no selection takes the edit at its start.
      if (!points) {
        at = canonical(host, host, 0);
        SELECTION.put(g.document, at[0], at[1]);
        points = SELECTION.points(g.document);
        if (!points) return null;
      }
      if (!editableAt(host, points[0]) || !editableAt(host, points[2])) return null;
      if (points[0] !== points[2] || points[1] !== points[3]) return deep(points);
      at = canonical(host, points[0], points[1]);
      if (kind === INSERT) return [at[0], at[1], at[0], at[1]];
      return deletion(host, at[0], at[1], kind === FORWARD);
    }

    // Whether an element holds anything drawn.
    function filled(element) {
      var c;
      for (c = FIRST(element); c; c = NEXT(c)) {
        if (isText(c)) { if (length(c) > 0 && drawn(c)) return true; continue; }
        if (isElement(c) && style(c).display !== 'none' && (isUnit(c) || filled(c))) return true;
      }
      return false;
    }
    // Takes a node out if it is an empty text or an inline element left with nothing; gives the boundary it leaves, or null.
    function prune(host, node) {
      var parent, i, c;
      var point = null;
      while (node && node !== host && within(host, node)) {
        if (isText(node)) {
          if (length(node) !== 0) break;
        } else {
          if (!isElement(node) || isUnit(node) || isBlock(node) || !isEditable(node)) break;
          for (c = FIRST(node); c && isText(c) && length(c) === 0; c = NEXT(c));
          if (c) break;
        }
        parent = PARENT(node);
        i = index(node);
        REMOVE_CHILD(parent, node);
        point = [parent, i];
        node = parent;
      }
      return point;
    }
    // A line that lost all it held keeps its height with a line break, as does the empty line after one.
    function holdLine(host, node, offset) {
      var block = isElement(node) ? node : PARENT(node), br, before, after;
      while (block !== host && !isBlock(block)) block = PARENT(block);
      if (!filled(block)) {
        br = CREATE_ELEMENT(host.ownerDocument, 'br');
        INSERT_BEFORE(block, br, null);
        return [block, 0];
      }
      if (isElement(node)) {
        before = adjacent(host, node, offset, false);
        after = adjacent(host, node, offset, true);
        if (isBreak(before) && !after) INSERT_BEFORE(node, CREATE_ELEMENT(host.ownerDocument, 'br'), childAt(node, offset));
      }
      return [node, offset];
    }
    // Keeps the white space around a change drawn as typed: a run of spaces alternates no-break spaces and spaces, and ends
    // with a no-break space where a space would collapse (not in white space that is kept as written).
    function rebalance(host, node, from, to) {
      var data, size, s, e, i, a, b;
      if (!isText(node) || REGEXP_TEST(KEPT, style(PARENT(node)).whiteSpace)) return;
      data = DATA(node);
      size = data.length;
      for (s = from; s > 0 && REGEXP_TEST(SPACE, data[s - 1]); s--);
      for (e = to; e < size && REGEXP_TEST(SPACE, data[e]); e++);
      for (i = s; i < e; i++) {
        if (!REGEXP_TEST(SPACE, data[i])) continue;
        a = i;
        while (i < size && REGEXP_TEST(SPACE, data[i])) i++;
        b = i;
        spaces(host, node, a, b);
      }
    }
    function spaces(host, node, a, b) {
      var data = DATA(node), size = data.length, count = b - a, near, first = false, last = false, out = '', k;
      // A space at the start (the end) of its line, or next to another space, needs to be a no-break space.
      if (a === 0) {
        near = adjacent(host, node, 0, false);
        first = !near || isBreak(near) || (isText(near) && DATA(near)[length(near) - 1] === ' ');
      }
      if (b === size) {
        near = adjacent(host, node, size, true);
        last = !near || isBreak(near) || (isText(near) && DATA(near)[0] === ' ');
      }
      for (k = 0; k < count; k++) out += k % 2 === 0 ? NBSP : ' ';
      if (count === 1 && !first && !last) out = ' ';
      if (last) out = STRING_SLICE(out, 0, count - 1) + NBSP;
      if (out !== STRING_SLICE(data, a, b)) REPLACE_DATA(node, a, count, out);
    }
    // Puts text at a boundary of the host, in a text there when there is one; gives the boundary after it.
    function insert(host, node, offset, text) {
      var near, made, end, br;
      if (!isText(node)) {
        near = childAt(node, offset - 1);
        if (near && isText(near)) { node = near; offset = length(near); }
        else {
          near = childAt(node, offset);
          if (near && isText(near)) { node = near; offset = 0; }
          else {
            made = CREATE_TEXT(host.ownerDocument, '');
            INSERT_BEFORE(node, made, near);
            node = made;
            offset = 0;
          }
        }
      }
      INSERT_DATA(node, offset, text);
      end = offset + text.length;
      rebalance(host, node, offset, end);
      // The line break that held an empty line open goes now that the line has text.
      br = NEXT(node);
      if (offset === 0 && end === length(node) && isBreak(br) && !adjacent(host, PARENT(br), index(br) + 1, true)) {
        near = adjacent(host, node, 0, false);
        if (!near || isBreak(near)) REMOVE_CHILD(PARENT(br), br);
      }
      return [node, end];
    }
    // Makes an edit: replaces what is selected (or what the key takes) with the text, keeps the line and places the caret;
    // false when nothing changed.
    function apply(host, kind, text) {
      var t = plan(host, kind), node, offset, last, point, range, at, collapsed;
      if (!t) return false;
      collapsed = t[0] === t[2] && t[1] === t[3];
      if (collapsed && kind !== INSERT) return false;
      node = t[0];
      offset = t[1];
      if (!collapsed) {
        last = t[2];
        range = CREATE_RANGE(host.ownerDocument);
        SET_START(range, t[0], t[1]);
        SET_END(range, t[2], t[3]);
        DELETE_CONTENTS(range);
        node = START_NODE(range);
        offset = START_OFFSET(range);
        // What the deletion emptied at its far end goes too.
        if (last !== node && !within(last, node)) prune(host, last);
      }
      if (kind === INSERT) {
        at = insert(host, node, offset, text);
        node = at[0];
        offset = at[1];
      } else {
        point = prune(host, node);
        if (point) { node = point[0]; offset = point[1]; }
        rebalance(host, node, offset, offset);
        at = holdLine(host, node, offset);
        at = canonical(host, at[0], at[1]);
        node = at[0];
        offset = at[1];
      }
      SELECTION.put(g.document, node, offset);
      return true;
    }
    // Moves the caret (or with extend the selection's focus) as an arrow, Home or End does; false when the selection is not the host's.
    function move(host, kind, extend) {
      var points = SELECTION.points(g.document);
      if (!points || !editableAt(host, points[0]) || !editableAt(host, points[2])) return false;
      SELECTION.move(g.document, extend ? 'extend' : 'move',
          kind === LEFT ? 'left' : kind === RIGHT ? 'right' : kind === HOME ? 'backward' : 'forward',
          kind === LEFT || kind === RIGHT ? 'character' : 'lineboundary');
      return true;
    }
    // What the engine asks of an editing host (bind_editing_target, _apply and _move).
    native.setEditingHook(function (what, host, kind, data) {
      var t;
      if (what === TARGET) {
        t = plan(host, kind);
        return t ? staticRange(t) : null;
      }
      return what === APPLY ? apply(host, kind, data) : move(host, kind, data);
    });
  })();
