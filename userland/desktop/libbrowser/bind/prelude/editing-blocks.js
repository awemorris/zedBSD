// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The blocks of an editing host: what Enter splits into paragraphs and list items and what Shift+Enter breaks into lines,
  // and how the lines around a deletion join.  editing.js calls these through EDITING and gives them what they use of it.  The
  // DOM is changed only through put, pull and write; a new element is put into the document empty and filled there, as an
  // element outside it has no style and cannot be edited; the walks are collected before anything moves, and each move is
  // checked, as a custom element's callback runs in between.
  if (EDITING.put) (function () {
    var isText = EDITING.isText, isElement = EDITING.isElement, isBlock = EDITING.isBlock, isUnit = EDITING.isUnit,
        isBreak = EDITING.isBreak, index = EDITING.index, childAt = EDITING.childAt, within = EDITING.within, style = EDITING.style,
        length = EDITING.length, drawn = EDITING.drawn, filled = EDITING.filled, adjacent = EDITING.adjacent,
        nothing = EDITING.nothing, squeeze = EDITING.squeeze, rebalance = EDITING.rebalance, spaced = EDITING.spaced, holdLine = EDITING.holdLine,
        held = EDITING.held, textAt = EDITING.textAt, put = EDITING.put, pull = EDITING.pull, write = EDITING.write,
        KEPT = EDITING.KEPT, CELLS = EDITING.CELLS, clearEnd = EDITING.clearEnd;
    var PARENT = EDITING.PARENT, FIRST = EDITING.FIRST, LAST = EDITING.LAST, NEXT = EDITING.NEXT, PREVIOUS = EDITING.PREVIOUS,
        DATA = EDITING.DATA, NAME = EDITING.NAME, OWNER = EDITING.OWNER, CREATE_ELEMENT = EDITING.CREATE_ELEMENT, CREATE_TEXT = EDITING.CREATE_TEXT;
    var CREATE_FRAGMENT = UNCURRY(g.Document.prototype.createDocumentFragment), INSERT_BEFORE = UNCURRY(g.Node.prototype.insertBefore),
        HAS_ATTRIBUTE = UNCURRY(g.Element.prototype.hasAttribute);
    var CLONE = UNCURRY(g.Node.prototype.cloneNode), REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var LINE = /\n/;
    // What a range a deletion takes is (in its fifth place): the empty paragraph after a table, or one thing taken whole.
    var TABLE = 1, UNIT = 2;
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
      var block = blockOf(host, node), b = boundary(node, offset), e, c, i, j, stop = null, outer = nodeArray();
      var levels = nodeArray(), moves = nodeArray(), list, copies = nodeArray(), top, inner, line, place;
      // The levels from the innermost up, and what follows the boundary (the branch) at each.
      c = b.next;
      for (e = b.parent; e !== host; e = PARENT(e)) {
        list = nodeArray();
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
      var list = PARENT(li), parent = PARENT(list), rest = nodeArray(), c, nested, made, br, copy, i;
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
      var block = blockOf(host, node), path = nodeArray(), e, i, named, made, place, br, empty, child, old, more;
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

    // A line that ends with a tab, spaces after it or not: what that white space becomes depends on what follows the line.
    var LOOSE = /[\t\f][ \t\f\u00A0]*$/;
    // The lines of a pasted text from an offset, each with its line break, up to the last of the text or one that LOOSE matches
    // when loose says so; end is the offset after them.
    function linesFrom(text, from, loose) {
      var lines = nodeArray(), start = from, at = from, line;
      for (; at < text.length; at++) {
        if (text[at] !== '\n' && text[at] !== '\r') continue;
        line = STRING_SLICE(text, start, at);
        if (!loose && REGEXP_TEST(LOOSE, line)) break;
        lines[lines.length] = line;
        if (text[at] === '\r' && text[at + 1] === '\n') at++;
        start = at + 1;
      }
      return { __proto__: null, lines: lines, end: start };
    }
    // The elements from the paragraph before the one the caret starts down to its text, when a line pasted into the caret's
    // paragraph and split off it would be just as that one is: elements of the same names, one in the other, none with an id of
    // its own, that hold the line's text alone.  Null otherwise.
    function lineShells(host, node, offset, line) {
      var block = blockOf(host, node), path = nodeArray(), shells = nodeArray(), e, c, i;
      if (block === host || WHOLE_BLOCKS[NAME(block)] === 1 || STRING_INDEX_OF(style(block).display, 'table') === 0) return null;
      if (!starts(host, block, node, offset)) return null;
      for (e = isText(node) ? PARENT(node) : node; e !== block; e = PARENT(e)) path[path.length] = e;
      path[path.length] = block;
      c = PREVIOUS(block);
      for (i = path.length - 1; i >= 0; i--) {
        if (!c || !isElement(c) || NAME(c) !== NAME(path[i]) || NAME(c) === 'a' || STRING_INDEX_OF(NAME(c), '-') >= 0) return null;
        if (i < path.length - 1 && HAS_ATTRIBUTE(c, 'id')) return null;
        shells[shells.length] = c;
        c = FIRST(c);
        if (!c || NEXT(c)) return null;
      }
      if (!isText(c) || DATA(c) !== (kept(c) ? line : spaced(line, true, true))) return null;
      return shells;
    }
    // Puts the lines of a pasted text from an offset into the host at once, just after a line break that ended the pasted line
    // given: as text where the host keeps plain lines, else as paragraphs like the one that holds that line, before the caret's.
    // The last line of the text is left to be inserted at the caret.  Gives the offset after what was put in (the one given when
    // the lines cannot be put in so).
    function pasteLines(host, text, from, line) {
      var points = SELECTION.points(g.document), node, offset, found, shells, box, top, inner, copy, string, lines, next, as, i, k;
      if (!points || points[0] !== points[2] || points[1] !== points[3] || !EDITING.editableAt(host, points[0])) return from;
      if (EDITING.formatting && EDITING.formatting.pending(host) !== null) return from;
      node = points[0];
      offset = points[1];
      if (plain(host)) {
        if (!isText(node) || !kept(node) || offset === 0 || DATA(node)[offset - 1] !== '\n') return from;
        // What held the line of the caret open after this text goes with the next line inserted, which comes first then.
        next = offset === length(node) ? NEXT(node) : null;
        if (next && (isBreak(next) || (isText(next) && DATA(next) === '\n'))) return from;
        found = linesFrom(text, from, true);
        lines = found.lines;
        if (lines.length === 0) return from;
        for (string = '', i = 0; i < lines.length; i++) string += lines[i] + '\n';
        write(node, offset, 0, string);
        SELECTION.put(g.document, node, offset + string.length);
        return found.end;
      }
      shells = lineShells(host, node, offset, line);
      if (shells === null) return from;
      as = kept(FIRST(shells[shells.length - 1]));
      found = linesFrom(text, from, as);
      lines = found.lines;
      if (lines.length === 0) return from;
      box = CREATE_FRAGMENT(OWNER(host));
      for (i = 0; i < lines.length; i++) {
        top = null;
        for (k = 0; k < shells.length; k++) {
          copy = CLONE(shells[k], false);
          if (top === null) top = copy;
          else INSERT_BEFORE(inner, copy, null);
          inner = copy;
        }
        if (lines[i] === '') copy = CREATE_ELEMENT(OWNER(host), 'br');
        else copy = CREATE_TEXT(OWNER(host), as ? lines[i] : spaced(lines[i], true, true));
        INSERT_BEFORE(inner, copy, null);
        INSERT_BEFORE(box, top, null);
      }
      node = blockOf(host, node);
      put(PARENT(node), box, node);
      return found.end;
    }

    // The table cell or caption a node is in, else the host.
    function cellOf(host, node) {
      var display;
      for (; node && node !== host; node = PARENT(node)) {
        if (!isElement(node)) continue;
        display = style(node).display;
        if (CELLS[display] === 1 || display === 'table-caption') return node;
      }
      return host;
    }
    // Whether a block, or one around it below the element that holds the other, is of a kind to keep when two are joined.
    function marked(host, block, other) {
      var e, name;
      for (e = block; e !== host && !within(e, other); e = PARENT(e)) {
        name = NAME(e);
        if (HEADINGS[name] === 1 || name === 'li' || name === 'blockquote' || name === 'pre') return true;
      }
      return false;
    }
    // Snapshot of the un-deepened selection end before clear() mutates the DOM.
    var lastClearOrig = null;
    // Takes out what a range covers, the start staying where it is: gives where the end is left.
    function clear(host, t) {
      var from = t[0], to = t[2], path = nodeArray(), chain = nodeArray(), nodes = nodeArray(), common, c, e, first, stop, mark = null, i, k, orig;
      orig = SELECTION.points(g.document);
      lastClearOrig = orig && isElement(orig[2]) ? { __proto__: null, endNode: orig[2], afterEnd: childAt(orig[2], orig[3]) } : null;
      if (from === to && isText(from)) {
        write(from, t[1], t[3] - t[1], '');
        return [from, t[1]];
      }
      // Every node to take is collected first, as the page's own code runs while they go.
      for (e = from; e; e = PARENT(e)) path[path.length] = e;
      for (common = to; common; common = PARENT(common)) {
        for (i = 0; i < path.length && path[i] !== common; i++);
        if (i < path.length) break;
      }
      if (from !== common) {
        if (!isText(from)) for (c = childAt(from, t[1]); c; c = NEXT(c)) nodes[nodes.length] = c;
        for (e = from; PARENT(e) !== common; e = PARENT(e)) for (c = NEXT(e); c; c = NEXT(c)) nodes[nodes.length] = c;
        first = NEXT(e);
      } else first = childAt(common, t[1]);
      for (e = to; e !== common; e = PARENT(e)) chain[chain.length] = e;
      stop = chain.length ? chain[chain.length - 1] : childAt(common, t[3]);
      for (c = first; c && c !== stop; c = NEXT(c)) nodes[nodes.length] = c;
      for (i = chain.length - 2; i >= 0; i--) for (c = FIRST(chain[i + 1]); c && c !== chain[i]; c = NEXT(c)) nodes[nodes.length] = c;
      if (to !== common && !isText(to)) for (c = FIRST(to), k = 0; c && k < t[3]; c = NEXT(c), k++) nodes[nodes.length] = c;
      if (!isText(to)) mark = childAt(to, t[3]);
      // The ends' texts lose what is in the range, then the nodes go.
      if (isText(from) && t[1] < length(from)) write(from, t[1], length(from) - t[1], '');
      if (isText(to) && t[3] > 0) write(to, 0, t[3], '');
      for (i = 0; i < nodes.length; i++) {
        if (!within(host, nodes[i])) continue;
        if (isElement(nodes[i]) && CELLS[style(nodes[i]).display] === 1) {
          while (FIRST(nodes[i])) pull(FIRST(nodes[i]));
        } else {
          pull(nodes[i]);
        }
      }
      if (isText(to)) return [to, 0];
      if (mark && PARENT(mark) === to) return [to, index(mark)];
      for (c = FIRST(to), k = 0; c; c = NEXT(c)) k++;
      return [to, k];
    }
    // The node after (before) a node in the host's tree order, past what is inside it; null at the host's end.
    function beyond(host, node, forward) {
      var sibling;
      for (; node && node !== host; node = PARENT(node)) {
        sibling = forward ? NEXT(node) : PREVIOUS(node);
        if (sibling) return sibling;
      }
      return null;
    }
    // The boundary at the end of the line after the last thing of it: before a line break (kept or not) that holds it open.
    function lineEnd(node) {
      var size;
      if (isText(node)) {
        size = length(node);
        if (kept(node) && DATA(node)[size - 1] === '\n') size--;
        return [node, size];
      }
      return [PARENT(node), isBreak(node) ? index(node) : index(node) + 1];
    }
    // The last thing shown inside an element; null for none.
    function lastShown(element) {
      var c, found;
      for (c = LAST(element); c; c = PREVIOUS(c)) {
        if (isText(c)) {
          if (shows(c)) return c;
          continue;
        }
        if (!isElement(c) || style(c).display === 'none') continue;
        if (!isEditable(c) || isUnit(c)) return c;
        found = lastShown(c);
        if (found) return found;
      }
      return null;
    }
    // The last cell of a table, or of what is inside it; null for none.
    function lastCell(element) {
      var c, found;
      for (c = LAST(element); c; c = PREVIOUS(c)) {
        if (!isElement(c)) continue;
        if (style(c).display === 'table-cell') return c;
        found = lastCell(c);
        if (found) return found;
      }
      return null;
    }
    // Whether a line break (or a kept one alone in a text) holds the last line of the block open.
    function holds(host, block, node) {
      if (!isBreak(node) && !(isText(node) && DATA(node) === '\n' && kept(node))) return false;
      return blockOf(host, node) === block && nothing(host, PARENT(node), index(node) + 1, true);
    }
    // What Backspace (Delete) takes where the block's edge is next to the caret: from the end of the line before it (to the
    // start of the line after it), a whole block such as a rule, or the empty paragraph after a table; null for nothing.
    function edge(host, node, offset, forward) {
      var block = blockOf(host, node), cell = cellOf(host, node), cur, child, display, at, last;
      cur = isText(node) ? beyond(host, node, forward) : childAt(node, forward ? offset : offset - 1) || beyond(host, node, forward);
      for (; cur; cur = child ? child : beyond(host, cur, forward)) {
        child = null;
        if (isElement(cur) && style(cur).display === 'none') continue;
        if (!isText(cur) && !isElement(cur)) continue;
        if (cellOf(host, cur) !== cell) return null;
        if (isText(cur)) {
          if (shows(cur) && !(forward && holds(host, block, cur))) break;
          continue;
        }
        if (!isEditable(cur)) {
          if (isBlock(cur)) return null;
          break;
        }
        display = style(cur).display;
        // A box laid out as a table with no cells is a block as any other.
        last = display === 'table' || display === 'inline-table' ? lastCell(cur) : null;
        if (last) {
          if (forward || !vacant(block)) return null;
          child = lastShown(last);
          at = child ? lineEnd(child) : [last, 0];
          return [at[0], at[1], node, offset, TABLE];
        }
        if (isUnit(cur)) {
          if (isBlock(cur)) return [PARENT(cur), index(cur), PARENT(cur), index(cur) + 1, UNIT, node, offset];
          if (forward && holds(host, block, cur)) continue;
          break;
        }
        child = forward ? FIRST(cur) : LAST(cur);
      }
      if (!cur) return null;
      if (!forward) {
        at = lineEnd(cur);
        return [at[0], at[1], node, offset];
      }
      at = isText(cur) ? [cur, 0] : [PARENT(cur), index(cur)];
      return [node, offset, at[0], at[1]];
    }
    // Whether anything shows after a boundary inside an element.
    function follows(element, node, offset) {
      var c;
      for (;;) {
        for (c = childAt(node, offset); c; c = NEXT(c)) if (shows(c)) return true;
        if (node === element) return false;
        offset = index(node) + 1;
        node = PARENT(node);
      }
    }
    // Ends a line at a kept "\n" of a text: the text after it goes into a text of its own, and the "\n" goes.  Gives the
    // boundary after the line.
    function cutText(node, at) {
      var rest = STRING_SLICE(DATA(node), at + 1);
      if (rest.length) put(PARENT(node), CREATE_TEXT(OWNER(node), rest), NEXT(node));
      write(node, at, length(node) - at, '');
      return [PARENT(node), index(node) + 1];
    }
    // Moves the first line of the block b into the block a, where the caret t stays; last is the node the range ended in.
    function join(host, t, a, b, last) {
      var e, c, cut = null, at, top = null, start, from, stop, moves = nodeArray(), before, prior, i, first, prev, size;
      var inside = within(a, b), orig = lastClearOrig;
      var endedAfterB = !!(orig && orig.endNode !== b && within(orig.endNode, b));
      lastClearOrig = null;
      // The line starts at b's start, or after the part of b that holds a.
      if (within(b, a)) {
        for (e = a; PARENT(e) !== b; e = PARENT(e));
        start = NEXT(e);
      } else start = FIRST(b);
      if (start) from = index(start);
      // It ends before a block, at a line break or at a kept "\n".
      for (c = start; c; c = c === b ? null : NEXT(c)) {
        while (c) {
          if (isElement(c) && isBlock(c)) cut = [PARENT(c), index(c)];
          else if (isBreak(c)) {
            cut = [PARENT(c), index(c)];
            pull(c);
          } else if (isText(c)) {
            at = kept(c) ? STRING_INDEX_OF(DATA(c), '\n') : -1;
            if (at >= 0) cut = cutText(c, at);
          } else if (isElement(c) && style(c).display !== 'none' && isEditable(c) && !isUnit(c) && FIRST(c)) {
            c = FIRST(c);
            continue;
          }
          break;
        }
        if (cut) break;
        while (c !== b && !NEXT(c)) c = PARENT(c);
      }
      // A line that ends inside inline elements takes them, the rest of them staying in copies in b.
      if (cut && cut[0] !== b) {
        for (top = cut[0]; PARENT(top) !== b; top = PARENT(top));
        if (follows(top, cut[0], cut[1])) divide(host, top, cut[0], cut[1], function (element) { return shell(element, true); });
      }
      if (start) {
        stop = cut && !top ? childAt(b, cut[1]) : null;
        for (c = childAt(b, from); c && c !== stop; c = NEXT(c)) {
          moves[moves.length] = c;
          if (c === top) break;
        }
      }
      // They go where the caret's inline elements end in a.
      if (t[0] === a) before = childAt(a, t[1]);
      else if (within(a, t[0])) {
        for (e = t[0]; PARENT(e) !== a; e = PARENT(e));
        before = NEXT(e);
      } else before = null;
      if (before) prior = PREVIOUS(before);
      else for (prior = FIRST(a); prior && NEXT(prior); prior = NEXT(prior));
      for (i = 0; i < moves.length; i++) if (!carry(host, moves[i], a, before)) break;
      if (!within(host, t[0])) return;
      clearEnd(host, within(host, last) ? last : b, t[0]);
      clearEnd(host, b, t[0]);
      var movedShown = false;
      for (i = 0; i < moves.length; i++) if (shows(moves[i])) { movedShown = true; break; }
      // When the original selection ended at a block boundary after an emptied b, join what follows b into a.
      if (!within(host, b) && !movedShown && endedAfterB && orig.afterEnd && within(host, orig.afterEnd)) {
        if (inside) {
          if (isText(t[0]) && NEXT(t[0]) === orig.afterEnd && isText(orig.afterEnd)) {
            size = length(t[0]);
            write(t[0], size, 0, DATA(orig.afterEnd));
            pull(orig.afterEnd);
            rebalance(host, t[0], size, size);
          }
          return;
        }
        var nextBlock = isBlock(orig.afterEnd) ? orig.afterEnd : PARENT(orig.afterEnd);
        if (nextBlock && within(host, nextBlock) && nextBlock !== a) {
          join(host, t, a, nextBlock, orig.afterEnd);
          return;
        }
      }
      // When the original selection ended at the end of an emptied block b itself (not after it), preserve a line break in a.
      if (!within(host, b) && !movedShown && !inside && orig && orig.endNode === b && PARENT(a) && adjacent(host, PARENT(a), index(a) + 1, true, true) !== null) {
        put(a, CREATE_ELEMENT(OWNER(host), 'br'), null);
        return;
      }
      // What was on a line of its own because b stood before it keeps that line.
      if (inside && !within(host, b) && !endedAfterB) {
        c = moves.length ? moves[moves.length - 1] : prior;
        at = c && PARENT(c) === a ? index(c) + 1 : 0;
        if (adjacent(host, a, at, true, true) !== null) put(a, CREATE_ELEMENT(OWNER(host), 'br'), childAt(a, at));
      }
      // Two texts that meet become one.
      first = moves.length && PARENT(moves[0]) === a ? moves[0] : null;
      prev = first && isText(first) ? PREVIOUS(first) : null;
      if (prev && isText(prev)) {
        size = length(prev);
        if (t[0] === a && t[1] === index(first)) {
          t[0] = prev;
          t[1] = size;
        }
        write(prev, size, 0, DATA(first));
        pull(first);
        rebalance(host, prev, size, size);
        return;
      }
      if (isText(t[0])) rebalance(host, t[0], t[1], t[1]);
      if (first && isText(first)) rebalance(host, first, 0, 0);
    }
    // Backspace where nothing is before the caret: leaves a list from an empty item, or empties a host that holds one empty
    // block alone (not a table, from its cells).  Gives the caret's boundary (null when the page took it away), or undefined when
    // nothing changes.
    function start(host, node, offset) {
      var item = itemOf(host, node), block, top, c;
      if (item && vacant(item) && leaves(host, item)) return leaveList(host, item);
      if (cellOf(host, node) !== host) return undefined;
      block = blockOf(host, node);
      if (block === host) return undefined;
      for (top = block; PARENT(top) !== host; top = PARENT(top));
      if (!isBlock(top) || !vacant(top)) return undefined;
      for (c = FIRST(host); c; c = NEXT(c)) if (c !== top && shows(c)) return undefined;
      pull(top);
      return held(host, host, 0);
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
    EDITING.cellOf = cellOf;
    EDITING.marked = marked;
    EDITING.clear = clear;
    EDITING.edge = edge;
    EDITING.join = join;
    EDITING.start = start;
    EDITING.pasteLines = pasteLines;
  })();
