// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The blocks of an editing host: what Enter splits into paragraphs and list items and what Shift+Enter breaks into lines.
  // editing.js calls these through EDITING and gives them what they use of it.  The DOM is changed only through put, pull and
  // write; a new element is put into the document empty and filled there, as an element outside it has no style and cannot be
  // edited; the walks are collected before anything moves, and each move is checked, as a custom element's callback runs in
  // between.
  if (EDITING.put) (function () {
    var isText = EDITING.isText, isElement = EDITING.isElement, isBlock = EDITING.isBlock, isUnit = EDITING.isUnit,
        isBreak = EDITING.isBreak, index = EDITING.index, childAt = EDITING.childAt, within = EDITING.within, style = EDITING.style,
        length = EDITING.length, drawn = EDITING.drawn, filled = EDITING.filled, adjacent = EDITING.adjacent,
        nothing = EDITING.nothing, squeeze = EDITING.squeeze, rebalance = EDITING.rebalance, holdLine = EDITING.holdLine,
        held = EDITING.held, textAt = EDITING.textAt, put = EDITING.put, pull = EDITING.pull, write = EDITING.write,
        KEPT = EDITING.KEPT, CELLS = EDITING.CELLS;
    var PARENT = EDITING.PARENT, FIRST = EDITING.FIRST, NEXT = EDITING.NEXT, PREVIOUS = EDITING.PREVIOUS, DATA = EDITING.DATA,
        NAME = EDITING.NAME, OWNER = EDITING.OWNER, CREATE_ELEMENT = EDITING.CREATE_ELEMENT, CREATE_TEXT = EDITING.CREATE_TEXT;
    var CLONE = UNCURRY(g.Node.prototype.cloneNode), REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var LINE = /\n/;
    // The elements a paragraph is not split within, as a copy of them would break the table or the control; the headings.
    var WHOLE_BLOCKS = { __proto__: null, 'pre': 1, 'caption': 1, 'summary': 1, 'form': 1 };
    var HEADINGS = { __proto__: null, 'h1': 1, 'h2': 1, 'h3': 1, 'h4': 1, 'h5': 1, 'h6': 1 };

    // The nearest block of a node (itself when it is one), else the host.
    function blockOf(host, node) {
      for (; node && node !== host; node = PARENT(node)) if (isBlock(node)) return node;
      return host;
    }
    // Whether the host keeps its text as plain lines.
    function plain(host) { return editableState(host) === 'plaintext-only'; }
    // Whether the white space where a boundary's node is is kept as written.
    function kept(node) { return REGEXP_TEST(KEPT, style(isText(node) ? PARENT(node) : node).whiteSpace); }
    // Whether a node shows anything.
    function shows(node) {
      if (isText(node)) return length(node) > 0 && (drawn(node) || (kept(node) && REGEXP_TEST(LINE, DATA(node))));
      if (!isElement(node) || style(node).display === 'none') return false;
      return isUnit(node) || !isEditable(node) || filled(node);
    }
    // The line breaks of an element that shows nothing else; -1 when it shows anything else.
    function breaks(element) {
      var c, count = 0, below;
      for (c = FIRST(element); c; c = NEXT(c)) {
        if (isText(c)) {
          if (shows(c)) return -1;
          continue;
        }
        if (!isElement(c) || style(c).display === 'none') continue;
        if (isBreak(c)) { count++; continue; }
        if (isUnit(c) || !isEditable(c)) return -1;
        below = breaks(c);
        if (below < 0) return -1;
        count += below;
      }
      return count;
    }
    // Whether an element shows nothing, or a line break alone.
    function vacant(element) {
      var count = breaks(element);
      return count === 0 || count === 1;
    }
    // A shallow copy of an element, with its id only when named; it is not in the document yet.
    function shell(element, named) {
      var copy = CLONE(element, false);
      if (!named) REMOVE_ATTRIBUTE(copy, 'id');
      return copy;
    }
    // Moves a node into another, both still in the host.
    function carry(host, node, to, before) {
      if (!within(host, node) || !within(host, to)) return false;
      return put(to, node, before);
    }
    // A boundary as a parent and the node after it, a text being split where the boundary is inside it; front is the boundary
    // on the side before it.
    function boundary(node, offset) {
      var size, made, parent;
      if (!isText(node)) return { __proto__: null, parent: node, next: childAt(node, offset), front: [node, offset] };
      size = length(node);
      parent = PARENT(node);
      if (offset <= 0) return { __proto__: null, parent: parent, next: node, front: [parent, index(node)] };
      if (offset >= size) return { __proto__: null, parent: parent, next: NEXT(node), front: [node, size] };
      made = CREATE_TEXT(OWNER(node), STRING_SLICE(DATA(node), offset));
      put(parent, made, NEXT(node));
      write(node, offset, size - offset, '');
      return { __proto__: null, parent: PARENT(node), next: made, front: [node, offset] };
    }
    // The list item a paragraph is split by: the nearest one of a list from the node's block up, or the block itself when it
    // is one; null when there is none below the host or a table cell, a caption or the like stands between.
    function itemOf(host, node) {
      var block = blockOf(host, node), e, parent, display;
      for (e = block; e !== host; e = parent) {
        parent = PARENT(e);
        if (NAME(e) === 'li' && (e === block || NAME(parent) === 'ul' || NAME(parent) === 'ol')) return e;
        display = style(e).display;
        if (CELLS[display] === 1 || display === 'table-caption' || WHOLE_BLOCKS[NAME(e)] === 1) return null;
      }
      return null;
    }
    // Whether an element of the levels, or one inside it, shows nothing (the nodes of each level up to the given one).
    function bare(moves, level) {
      var i, j;
      for (i = 0; i <= level; i++) for (j = 0; j < moves[i].length; j++) if (shows(moves[i][j])) return false;
      return true;
    }
    // The text just before a boundary (the boundary's own text, else the one beside it); null for none.
    function textBefore(host, node, offset) {
      var near = isText(node) ? node : adjacent(host, node, offset, false);
      return near && isText(near) ? near : null;
    }
    // Keeps the line and the white space of the two sides of a split, front a boundary before it and next the node after.
    function mend(host, front, next, hold) {
      var at = held(host, front[0], front[1]), text;
      if (at && hold) holdLine(host, at[0], at[1]);
      at = at && held(host, front[0], front[1]);
      text = at && textBefore(host, at[0], at[1]);
      if (text) rebalance(host, text, length(text), length(text));
      if (next && isText(next) && within(host, next)) rebalance(host, next, 0, 0);
    }
    // Moves what follows a boundary into copies of the elements from the node up to unit (the host's children when unit is the
    // host, whose copy make gives as the new block); make(e) gives the copy of an element e.  Gives the outermost copy, the
    // copy of the node's block, the innermost copy and the boundary on the side before; null when the page's own code took
    // unit away while it was copied.
    function divide(host, unit, node, offset, make) {
      var block = blockOf(host, node), b = boundary(node, offset), e, c, i, j, stop = null, outer = [];
      var levels = [], moves = [], list, copies = [], top, inner, line, place;
      // The levels from the innermost up, and what follows the boundary (the branch) at each.
      c = b.next;
      for (e = b.parent; e !== host; e = PARENT(e)) {
        list = [];
        for (; c; c = NEXT(c)) list[list.length] = c;
        levels[levels.length] = e;
        moves[moves.length] = list;
        if (e === unit) break;
        c = NEXT(e);
      }
      // Of the host's own children only what comes before the next block follows.
      if (unit === host) {
        for (; c; c = NEXT(c)) {
          if (isBlock(c)) { stop = c; break; }
          outer[outer.length] = c;
        }
        top = make(host);
        put(host, top, stop);
      } else {
        top = make(unit);
        if (!within(host, unit)) return null;
        put(PARENT(unit), top, NEXT(unit));
      }
      // The copies are put from the outside in, empty; a link with nothing to show after the boundary is not copied.
      inner = top;
      line = top;
      for (i = unit === host ? levels.length - 1 : levels.length - 2; i >= 0; i--) {
        e = levels[i];
        if (NAME(e) === 'a' && !isBlock(e) && bare(moves, i)) continue;
        place = make(e);
        put(inner, place, null);
        inner = place;
        copies[i] = place;
        if (e === block) line = place;
      }
      if (unit !== host) copies[levels.length - 1] = top;
      // A level with no copy gives its nodes to the one outside it.
      place = top;
      for (i = levels.length - 1; i >= 0; i--) {
        if (copies[i]) place = copies[i];
        else copies[i] = place;
      }
      // The nodes move from the inside out, after the copies already there.
      for (i = 0; i < levels.length; i++) {
        for (j = 0; j < moves[i].length; j++) {
          if (!carry(host, moves[i][j], copies[i], null)) return { __proto__: null, top: top, line: line, inner: inner, front: b.front };
        }
      }
      for (j = 0; j < outer.length; j++) if (!carry(host, outer[j], top, null)) break;
      return { __proto__: null, top: top, line: line, inner: inner, front: b.front };
    }
    // Breaks the line at a boundary: a line break, or a "\n" where the white space keeps it (always a line break when asked).
    function lineBreak(host, node, offset, always) {
      var t = [node, offset, node, offset], text, size, at, b, br, last, more, near, caret;
      squeeze(host, t, 0);
      offset = t[1];
      text = !always && (plain(host) || (kept(node) && NAME(blockOf(host, node)) !== 'pre'));
      if (text) {
        at = textAt(host, node, offset);
        node = at[0];
        offset = at[1];
        // At the end of its block the last line break is not seen: one more holds the new line open.
        size = nothing(host, node, offset, true) ? 2 : 1;
        write(node, offset, 0, size === 2 ? '\n\n' : '\n');
        caret = [node, offset + 1];
        rebalance(host, node, offset, offset + size);
      } else {
        last = nothing(host, node, offset, true);
        b = boundary(node, offset);
        br = CREATE_ELEMENT(OWNER(host), 'br');
        put(b.parent, br, b.next);
        // A line break at the block's end holds no line: a second one holds the new line open.
        if (last) {
          more = CREATE_ELEMENT(OWNER(host), 'br');
          put(b.parent, more, b.next);
        }
        caret = [b.parent, index(br) + 1];
        near = childAt(b.parent, caret[1]);
        if (near && isText(near)) caret = [near, 0];
        mend(host, b.front, near, false);
      }
      return held(host, caret[0], caret[1]);
    }
    // Whether an item can be taken out of its list: the list is a list element inside the host.
    function leaves(host, li) {
      var list = PARENT(li);
      return !!list && list !== host && within(host, list) && (NAME(list) === 'ul' || NAME(list) === 'ol');
    }
    // Takes an empty item out of its list, to a new item after its parent item, or to a paragraph after the list; the items that
    // follow it go into a list of their own after it.
    function leaveList(host, li) {
      var list = PARENT(li), parent = PARENT(list), rest = [], c, nested, made, br, copy, i;
      for (c = NEXT(li); c; c = NEXT(c)) rest[rest.length] = c;
      nested = NAME(parent) === 'li';
      for (c = NEXT(list); nested && c; c = NEXT(c)) if (shows(c)) nested = false;
      if (nested) {
        made = CREATE_ELEMENT(OWNER(host), 'li');
        put(PARENT(parent), made, NEXT(parent));
      } else {
        made = CREATE_ELEMENT(OWNER(host), NAME(parent) === 'ul' || NAME(parent) === 'ol' ? 'li' : EDITING.separator);
        put(parent, made, NEXT(list));
      }
      br = CREATE_ELEMENT(OWNER(host), 'br');
      put(made, br, null);
      if (rest.length) {
        copy = shell(list, false);
        if (nested) put(made, copy, null);
        else put(PARENT(made), copy, NEXT(made));
        for (i = 0; i < rest.length; i++) if (!carry(host, rest[i], copy, null)) break;
      }
      pull(li);
      for (c = FIRST(list); c && !isElement(c); c = NEXT(c));
      if (!c) pull(list);
      return held(host, made, 0);
    }
    // The first line break inside an element; null for none.
    function firstBreak(element) {
      var c, found;
      for (c = FIRST(element); c; c = NEXT(c)) {
        if (isBreak(c)) return c;
        if (isElement(c)) {
          found = firstBreak(c);
          if (found) return found;
        }
      }
      return null;
    }
    // Puts an empty paragraph before a boundary at the start of a paragraph: a copy of unit and of the elements inside it
    // before it, or in the host itself a new paragraph before the boundary's child.  Gives where the caret stays, or goes.
    function openBefore(host, unit, node, offset) {
      var block = blockOf(host, node), path = [], e, i, named, made, place, br, empty, child, old, more;
      br = CREATE_ELEMENT(OWNER(host), 'br');
      if (unit !== host) {
        for (e = isText(node) ? PARENT(node) : node; e && e !== unit; e = PARENT(e)) path[path.length] = e;
        made = shell(unit, true);
        put(PARENT(unit), made, unit);
        place = made;
        // The copies of the elements down to the block keep their ids; the inline ones inside it do not, and links are left out.
        named = block !== unit;
        for (i = path.length - 1; i >= 0; i--) {
          e = path[i];
          if (named || NAME(e) !== 'a') {
            child = shell(e, named);
            put(place, child, null);
            place = child;
          }
          if (e === block) named = false;
        }
        put(place, br, null);
        return held(host, node, offset);
      }
      empty = vacant(host);
      old = empty ? firstBreak(host) : null;
      child = null;
      if (node === host) child = childAt(host, offset);
      else for (child = node; PARENT(child) !== host; child = PARENT(child));
      made = CREATE_ELEMENT(OWNER(host), EDITING.separator);
      put(host, made, child);
      put(made, br, null);
      if (!empty) {
        // A caret that is a place among the host's children is past the paragraph put before it.
        if (node === host) offset++;
        return held(host, node, offset);
      }
      more = CREATE_ELEMENT(OWNER(host), EDITING.separator);
      put(host, more, NEXT(made));
      put(more, CREATE_ELEMENT(OWNER(host), 'br'), null);
      if (old) pull(old);
      return held(host, more, 0);
    }
    // Whether nothing comes before a boundary in the paragraph from the block up to unit.
    function starts(host, unit, node, offset) {
      var e, c;
      if (!nothing(host, node, offset, false)) return false;
      for (e = blockOf(host, node); e !== unit && e !== host; e = PARENT(e)) {
        for (c = PREVIOUS(e); c; c = PREVIOUS(c)) if (shows(c)) return false;
      }
      return true;
    }
    // Whether nothing but the block's last line break comes after a boundary.
    function ends(host, node, offset) {
      var near;
      if (nothing(host, node, offset, true)) return true;
      if (isText(node) && offset < length(node)) return false;
      near = adjacent(host, node, offset, true, true);
      return isBreak(near) && nothing(host, PARENT(near), index(near) + 1, true);
    }
    // Splits the paragraph at a boundary (Enter): leaves a list from an empty item, opens an empty paragraph before one at its
    // start, else moves what follows into a new paragraph.  Gives the caret's boundary, or null when the page took it away.
    // With paste, the paragraph of a pasted line is split: no list is left and a heading stays a heading.
    function paragraph(host, node, offset, paste) {
      var block = blockOf(host, node), t = [node, offset, node, offset], item, unit, last, d, near, caret;
      squeeze(host, t, 0);
      offset = t[1];
      if (plain(host)) return lineBreak(host, node, offset);
      if ((block === host && !isBlock(host)) || WHOLE_BLOCKS[NAME(block)] === 1 || STRING_INDEX_OF(style(block).display, 'table') === 0)
        return lineBreak(host, node, offset, true);
      item = paste ? null : itemOf(host, node);
      if (item && vacant(item) && leaves(host, item)) return leaveList(host, item);
      unit = item ? item : block;
      if (starts(host, unit, node, offset)) return openBefore(host, unit, node, offset);
      last = !paste && ends(host, node, offset);
      d = divide(host, unit, node, offset, function (e) {
        if (e === host || (last && e === block && HEADINGS[NAME(e)] === 1)) return CREATE_ELEMENT(OWNER(host), EDITING.separator);
        return shell(e, within(e, block) && within(unit, e));
      });
      if (!d) return null;
      // A new paragraph with nothing in its first line keeps the line with a line break.
      if (adjacent(host, d.line, 0, true, true) === null) put(d.inner, CREATE_ELEMENT(OWNER(host), 'br'), FIRST(d.inner));
      near = adjacent(host, d.line, 0, true, true);
      if (near && isText(near)) caret = [near, 0];
      else if (near) caret = [PARENT(near), index(near)];
      else caret = [d.inner, 0];
      mend(host, d.front, near, true);
      return held(host, caret[0], caret[1]);
    }

    EDITING.paragraph = paragraph;
    EDITING.lineBreak = lineBreak;
    EDITING.blockOf = blockOf;
    EDITING.vacant = vacant;
    EDITING.shell = shell;
    EDITING.carry = carry;
    EDITING.divide = divide;
    EDITING.itemOf = itemOf;
    EDITING.leaves = leaves;
    EDITING.leaveList = leaveList;
    EDITING.plain = plain;
  })();
