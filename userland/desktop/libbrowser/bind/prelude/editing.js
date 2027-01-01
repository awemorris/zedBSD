// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Editing an editing host (contenteditable): what a key or an input method's composition and commit reach and change in the
  // DOM, and StaticRange, the target of an edit.  The engine fires the composition events, beforeinput, textInput and input around
  // the change (page/editing.c); this part says what an edit reaches and makes it, with the built-ins taken before any script of
  // the page ran.
  // What the parts that split and join blocks (editing-blocks) and this part give each other; this part is read first, so they
  // look up each name when they call it.  The separator is the element a new paragraph is made of where no block gives one.
  var EDITING = { paragraph: null, lineBreak: null, staticRange: null, separator: 'div' };
  if (typeof g.Range === 'function' && typeof g.AbstractRange === 'function' && typeof g.Node === 'function' && typeof g.getComputedStyle === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var N = g.Node.prototype, R = g.Range.prototype, AR = g.AbstractRange.prototype, D = g.Document.prototype, CD = g.CharacterData.prototype;
    var KIND = getter(N, 'nodeType'), PARENT = getter(N, 'parentNode'), FIRST = getter(N, 'firstChild'), LAST = getter(N, 'lastChild'),
        NEXT = getter(N, 'nextSibling'), PREVIOUS = getter(N, 'previousSibling'), OWNER = getter(N, 'ownerDocument');
    var INSERT_BEFORE = UNCURRY(N.insertBefore), REMOVE_CHILD = UNCURRY(N.removeChild);
    var DATA = getter(CD, 'data'), INSERT_DATA = UNCURRY(CD.insertData), REPLACE_DATA = UNCURRY(CD.replaceData);
    var NAME = getter(g.Element.prototype, 'localName'), HAS_ATTR = UNCURRY(g.Element.prototype.hasAttribute);
    var PUT_MARKUP = native.putMarkup;
    var CREATE_TEXT = UNCURRY(D.createTextNode), CREATE_ELEMENT = NATIVE_CREATE_ELEMENT, CREATE_RANGE = UNCURRY(D.createRange),
        SET_START = UNCURRY(R.setStart), SET_END = UNCURRY(R.setEnd),
        START_NODE = getter(AR, 'startContainer'), START_OFFSET = getter(AR, 'startOffset'), END_NODE = getter(AR, 'endContainer'),
        END_OFFSET = getter(AR, 'endOffset'), RANGE_TEXT = UNCURRY(R.toString), TEXT_CONTENT = getter(N, 'textContent');
    var STYLE = g.getComputedStyle;
    var BOUNDS = UNCURRY(g.Element.prototype.getBoundingClientRect);
    // The edits and the moves of the engine (BIND_EDIT_* and BIND_CARET_*) and what it asks (the target, the change, the move).
    var INSERT = 0, BACKWARD = 1, FORWARD = 2, PARAGRAPH = 3, LINE_BREAK = 4, CUT = 5, INSERT_HTML = 6, WORD_BACKWARD = 7, WORD_FORWARD = 8, PASTE = 9,
        PASTE_HTML = 12, BOLD = 15, STRIKE = 18, PASTE_HTML_ALONE = 19;
    // How Selection.modify() is asked for each move, in the order of BIND_CARET_*.
    var MOVES = [['left', 'character'], ['right', 'character'], ['backward', 'lineboundary'], ['forward', 'lineboundary'], ['backward', 'line'], ['forward', 'line'],
                 ['left', 'word'], ['right', 'word'], ['backward', 'documentboundary'], ['forward', 'documentboundary'],
                 ['backward', 'paragraph'], ['forward', 'paragraph'], ['backward', 'page'], ['forward', 'page']];
    // In a vertical line the arrows move as the lines lie: the move of BIND_CARET_* each takes there.  Those across the
    // lines go by lines (with Control, by paragraphs) and those along them by characters (by words): to the left is the next
    // line in vertical-rl and sideways-rl and the one before in vertical-lr and sideways-lr, and up is back along the line
    // but in sideways-lr, whose lines run upward.
    var TURNED = { __proto__: null,
      'vertical-rl': [5, 4, 2, 3, 0, 1, 11, 10, 8, 9, 6, 7, 12, 13],
      'sideways-rl': [5, 4, 2, 3, 0, 1, 11, 10, 8, 9, 6, 7, 12, 13],
      'vertical-lr': [4, 5, 2, 3, 0, 1, 10, 11, 8, 9, 6, 7, 12, 13],
      'sideways-lr': [4, 5, 2, 3, 1, 0, 10, 11, 8, 9, 7, 6, 12, 13] };
    var TARGET = 0, APPLY = 1, MOVE = 2, COMPOSE_TARGET = 3, COMPOSE = 4, AROUND_TARGET = 5, AROUND = 6, RANGE_START = 7, NOTE = 8, HISTORY = 9, RESTORE = 10;
    // What the history calls a composition and an input method's deletion (BIND_EDIT_COMPOSE and _AROUND).
    var EDIT_COMPOSE = 10, EDIT_AROUND = 11;
    // What a range a deletion takes is, in its fifth place (editing-blocks holds the same numbers): the empty paragraph after a
    // table, or one thing taken whole, the caret then staying where the sixth and seventh places say.
    var TABLE = 1, UNIT = 2;
    // The displays of the blocks: a deletion at one's edge joins the lines.
    var BLOCKS = { __proto__: null, 'block': 1, 'flex': 1, 'grid': 1, 'list-item': 1, 'table': 1, 'table-caption': 1, 'table-cell': 1, 'table-row': 1, 'flow-root': 1, '-webkit-box': 1 };
    // Block-level HTML tag names recognized on detached parsed fragments.
    var BLOCK_TAGS = { __proto__: null, p: 1, div: 1, h1: 1, h2: 1, h3: 1, h4: 1, h5: 1, h6: 1, ul: 1, ol: 1, li: 1, blockquote: 1, pre: 1, table: 1, hr: 1, section: 1, article: 1, header: 1, footer: 1, nav: 1, aside: 1, main: 1, figure: 1, figcaption: 1, dl: 1, dt: 1, dd: 1, address: 1, form: 1, fieldset: 1, details: 1, summary: 1 };
    // The elements deleted whole, as one character is.
    var UNITS = { __proto__: null, 'br': 1, 'img': 1, 'input': 1, 'textarea': 1, 'select': 1, 'button': 1, 'video': 1, 'audio': 1, 'canvas': 1, 'iframe': 1, 'svg': 1, 'progress': 1, 'meter': 1, 'hr': 1 };
    // The elements drawn by what they hold outside the document (a plugin's, a formula's), which are never empty.
    var REPLACED = { __proto__: null, 'embed': 1, 'object': 1, 'math': 1 };
    // The elements a deletion that emptied them leaves in place, as they hold the shape of a table.
    var CELLS = { __proto__: null, 'table-cell': 1 };
    // A character with what joins it (marks, joiners, variation selectors, skin tones and tags), a flag being two of the regional
    // indicators.
    var CLUSTER = /\r\n|[\u{1F1E6}-\u{1F1FF}]{2}|[^](?:[\p{M}\u200C\uFE00-\uFE0F\u{1F3FB}-\u{1F3FF}\u{E0020}-\u{E007F}\u{E0100}-\u{E01EF}]|\u200D[^])*/gu;
    // What Backspace takes whole and not its last character alone: a CRLF, a flag, and characters joined into one picture.
    var WHOLE = /^\r\n$|^[\u{1F1E6}-\u{1F1FF}]{2}$|\u200D\p{Extended_Pictographic}|[\uFE00-\uFE0F\u20E3\u{1F3FB}-\u{1F3FF}\u{E0020}-\u{E007F}\u{E0100}-\u{E01EF}]/u;
    var REGIONAL = /^[\u{1F1E6}-\u{1F1FF}]$/u;
    // The white space that runs together as it is drawn, a space as a key types it, and text of nothing but white space.
    var COLLAPSED = /^[ \t\n\r\f]$/, SPACE = /^[ \u00A0]$/, BLANK = /^[ \t\n\r\f]*$/, KEPT = /^pre|^break/, LINE = /\n/, NBSP = '\u00A0';
    // Nothing but white space, a no-break space among it, and a character a word is made of.
    var SPACES = /^\s*$/, WORDY = /^[\p{L}\p{N}\p{M}_]/u;
    // The most characters looked at for one character's joiners.
    var WINDOW = 64;

    // What an input method composes: the host, the live Range of its text, and the host's content and the text's place and size
    // in it as the last change of this part left them (null while nothing is composed).  And where the last insert put its text.
    var composition = null, placed = null;

    // StaticRange, a range that is not kept up with the document.
    var ENDS = new SAFE_WEAK_MAP();
    function StaticRange(init) {
      if (new.target === undefined) throw new SAFE_TYPE_ERROR("Failed to construct 'StaticRange': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      if (init === null || typeof init !== 'object' || init.startContainer === undefined || init.startOffset === undefined || init.endContainer === undefined || init.endOffset === undefined)
        throw new SAFE_TYPE_ERROR("Failed to construct 'StaticRange': the range's four members are required.");
      KIND(init.startContainer);
      KIND(init.endContainer);
      WEAK_MAP_SET(ENDS, this, [init.startContainer, init.startOffset >>> 0, init.endContainer, init.endOffset >>> 0]);
    }
    OBJECT_SET_PROTOTYPE_OF(StaticRange.prototype, AR);
    OBJECT_SET_PROTOTYPE_OF(StaticRange, g.AbstractRange);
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
    // What getComposedRanges() (selection.js) makes its ranges with.
    EDITING.staticRange = staticRange;

    // The only three functions of an edit that change the DOM, so that the history records the changes here (UNDO.record).  A
    // node with a parent given to put is first taken out through pull.
    // Puts a node into a parent before a child of it (at its end for null); false when the page's own code kept the node where it was.
    function put(parent, node, before) {
      var kids = null, c, i;
      if (PARENT(node)) pull(node);
      if (PARENT(node)) return false;
      if (before && PARENT(before) !== parent) before = null;
      // A fragment leaves its children in the parent, each of which the history keeps.
      if (UNDO.record !== null && KIND(node) === 11) {
        kids = { __proto__: null, length: 0 };
        for (c = FIRST(node); c; c = NEXT(c)) kids[kids.length++] = c;
      }
      INSERT_BEFORE(parent, node, before);
      if (UNDO.record !== null) {
        if (kids === null) UNDO.record.put(node, parent);
        else for (i = 0; i < kids.length; i++) UNDO.record.put(kids[i], parent);
      }
      return true;
    }
    // Takes a node out of its parent.
    function pull(node) {
      var parent = PARENT(node), next, prev;
      if (!parent) return;
      if (UNDO.record !== null) {
        next = NEXT(node);
        prev = PREVIOUS(node);
      }
      REMOVE_CHILD(parent, node);
      if (UNDO.record !== null && PARENT(node) !== parent) UNDO.record.pulled(node, parent, next, prev);
    }
    // Writes a string in place of the count of characters of a text from an offset.
    function write(text, offset, count, string) {
      var removed = null;
      if (UNDO.record !== null) removed = count === 0 ? '' : STRING_SLICE(DATA(text), offset, offset + count);
      if (count === 0) INSERT_DATA(text, offset, string);
      else REPLACE_DATA(text, offset, count, string);
      if (UNDO.record !== null && removed !== null) UNDO.record.wrote(text, offset, removed, string);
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
    // Whether a part of a text has a width where it is drawn.
    function wide(node, from, to) {
      var list = native.textRects ? native.textRects(node, from, to) : null, i;
      for (i = 0; list && i + 3 < list.length; i += 4) if (list[i + 2] > 0) return true;
      return false;
    }
    // Whether a text shows anything (white space alone may have collapsed to nothing).
    function drawn(node) {
      var data = DATA(node);
      return !REGEXP_TEST(BLANK, data) || wide(node, 0, data.length);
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
    // or an element deleted whole; null for none.  With any, an element that is not edited is given too, so that null says that
    // there is nothing to the block's edge (the rest of a text the boundary is in is not looked at).
    function adjacent(host, node, offset, forward, any) {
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
        if (isBlock(cur)) return null;
        if (!isEditable(cur)) return any ? cur : null;
        if (isUnit(cur)) return cur;
        child = forward ? FIRST(cur) : LAST(cur);
        cur = child ? child : beside(host, cur, forward);
      }
      return null;
    }
    // Whether there is nothing from a boundary to the block's edge in a direction.
    function nothing(host, node, offset, forward) {
      if (isText(node) && offset !== (forward ? length(node) : 0)) return false;
      return adjacent(host, node, offset, forward, true) === null;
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
      if (inner === node) return [node, offset];
      // At the end of a block that ends with no text, the caret is after what it ends with.
      if (!forward && c) return canonical(host, inner, index(c) + 1);
      // A block with no text in it (its line break alone) takes the caret itself.
      return [inner, 0];
    }
    // Where a caret at a boundary is edited: at the end of the text before it, when there is one, else at the start of the one
    // after, or in the block beside it.
    function canonical(host, node, offset) {
      var near, before, next;
      // White space that is not drawn (the indentation of the markup) holds no caret: the boundary there does.
      if (isText(node) && !drawn(node) && !REGEXP_TEST(KEPT, style(PARENT(node)).whiteSpace)) {
        offset = index(node) + (offset > 0 ? 1 : 0);
        node = PARENT(node);
      }
      if (isText(node) && offset > 0) return [node, offset];
      before = adjacent(host, node, offset, false, true);
      if (before && isText(before)) return [before, length(before)];
      if (!isText(node)) {
        near = adjacent(host, node, offset, true, true);
        if (near && isText(near)) return [near, 0];
        // A line break with nothing after it in its block ends its line, and the caret after it is at that line's end.
        next = shownFrom(childAt(node, offset), true);
        if (!near && isBreak(before) && !(next && isBlock(next))) return canonical(host, PARENT(before), index(before));
        // The caret after a picture, a field or what is not edited stays there, not in the block after it.
        if (!near && (!before || isBreak(before))) return intoBlock(host, node, offset);
      }
      return [node, offset];
    }
    // Whether an offset of a text is between the halves of a surrogate pair.
    function splits(data, offset) {
      return offset > 0 && offset < data.length && data[offset - 1] >= '\uD800' && data[offset - 1] <= '\uDBFF' && data[offset] >= '\uDC00' && data[offset] <= '\uDFFF';
    }
    // The ends of the character before (after) an offset of a text.
    function clusterBefore(data, offset) {
      var from = offset > WINDOW ? offset - WINDOW : 0, part, m, at = 0;
      // The characters looked at start at a whole one, and flags pair from the first of their run.
      if (splits(data, from)) from--;
      while (from >= 2 && REGEXP_TEST(REGIONAL, STRING_SLICE(data, from - 2, from))) from -= 2;
      part = STRING_SLICE(data, from, offset);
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
    // Where Backspace starts from an offset of a text: the last character alone, unless it is joined into one picture.
    function backspaceStart(data, offset) {
      var from = clusterBefore(data, offset);
      if (REGEXP_TEST(WHOLE, STRING_SLICE(data, from, offset))) return from;
      return offset - (splits(data, offset - 1) ? 2 : 1);
    }
    // The run of white space around an offset of a text, and whether it is drawn as nothing at the start (lead) or the end
    // (trail) of its line rather than as one space; null for none, or in white space that is kept as written.
    function run(host, node, offset) {
      var data, s, e, near, lead = false, trail = false;
      if (!isText(node) || REGEXP_TEST(KEPT, style(PARENT(node)).whiteSpace)) return null;
      data = DATA(node);
      for (s = offset; s > 0 && REGEXP_TEST(COLLAPSED, data[s - 1]); s--);
      for (e = offset; e < data.length && REGEXP_TEST(COLLAPSED, data[e]); e++);
      if (s === e) return null;
      if (s === 0) {
        near = adjacent(host, node, 0, false);
        lead = !near || isBreak(near) || (isText(near) && REGEXP_TEST(COLLAPSED, DATA(near)[length(near) - 1]));
      }
      if (e === data.length) {
        near = adjacent(host, node, e, true);
        trail = !near || isBreak(near);
      }
      // Nothing is found past what is not edited or past an empty element, where the run is not at its line's end: it is drawn.
      if ((lead || trail) && wide(node, s, e)) lead = trail = false;
      return { __proto__: null, s: s, e: e, lead: lead, trail: trail };
    }
    // The offset that stands for a caret in or beside a run, as all of them are drawn at one place.
    function represent(host, node, offset) {
      var r = run(host, node, offset);
      if (!r) return offset;
      if (r.lead) return r.e;
      if (r.trail) return r.s;
      return offset > r.s ? r.s + 1 : r.s;
    }
    // Writes the run of white space at one end of a range as it is drawn, so that an edit beside it shows what was there, and
    // moves the range's ends with it.
    function squeeze(host, t, i) {
      var node = t[i], r = run(host, node, t[i + 1]), out, k;
      if (!r) return;
      out = r.lead || r.trail ? '' : ' ';
      if (STRING_SLICE(DATA(node), r.s, r.e) === out) return;
      write(node, r.s, r.e - r.s, out);
      for (k = 0; k < t.length && k < 4; k += 2) {
        if (t[k] === node && t[k + 1] > r.s) t[k + 1] = t[k + 1] >= r.e ? t[k + 1] - (r.e - r.s) + out.length : r.s + out.length;
      }
    }
    // The text a boundary touches on one side when it is another than the boundary's own; null for none.
    function touched(host, node, offset, forward) {
      var near = isText(node) && offset !== (forward ? length(node) : 0) ? null : adjacent(host, node, offset, forward);
      return near && isText(near) ? near : null;
    }
    // Squeezes the white space of the text before (after) a boundary, up to the boundary.
    function squeezeBeside(host, node, offset, forward) {
      var near = touched(host, node, offset, forward);
      if (near) squeeze(host, [near, forward ? 0 : length(near)], 0);
    }
    // What Backspace (Delete) takes of a text at an offset: one character, or a run of white space as it is drawn; null when
    // the text has nothing to give on that side.
    function take(host, node, offset, forward) {
      var data = DATA(node), r = run(host, node, offset);
      if (r && (forward ? offset < r.e : offset > r.s)) {
        // The space the run is drawn as is taken; a run drawn as nothing is passed over.
        if (!r.lead && !r.trail && (!forward || offset === r.s)) return [node, r.s, node, r.s + 1];
        offset = forward ? r.e : r.s;
      }
      if (forward) return offset < data.length ? [node, offset, node, clusterAfter(data, offset)] : null;
      return offset > 0 ? [node, backspaceStart(data, offset), node, offset] : null;
    }
    // Whether only a kept line break that holds the block's last line open comes after an offset of a text.
    function heldBreak(host, node, offset) {
      return length(node) === offset + 1 && DATA(node)[offset] === '\n' && broken(node) && adjacent(host, node, offset, true, true) === null;
    }
    // The range of one node alone.
    function single(node) {
      var parent = PARENT(node), i = index(node);
      return [parent, i, parent, i + 1];
    }
    // The range Backspace (Delete) takes from a caret; collapsed when there is nothing to take.  At the block's edge it is what
    // joins the lines (editing-blocks).
    function deletion(host, node, offset, forward) {
      var leaf, near, range, found = null;
      // A line break that ends its block holds its line open, so Delete leaves it.
      if (!(forward && isText(node) && heldBreak(host, node, offset))) {
        if (isText(node)) found = take(host, node, offset, forward);
        if (found) return found;
        leaf = adjacent(host, node, offset, forward);
        if (leaf && isText(leaf)) {
          found = take(host, leaf, forward ? 0 : length(leaf), forward);
          return found ? found : [node, offset, node, offset];
        }
        if (leaf && !(forward && isBreak(leaf) && nothing(host, PARENT(leaf), index(leaf) + 1, true))) return single(leaf);
        // An inline thing that is not edited is taken whole.
        near = leaf ? null : adjacent(host, node, offset, forward, true);
        if (near && isElement(near) && !isEditable(near)) return single(near);
      }
      range = EDITING.edge(host, node, offset, forward);
      return range ? range : [node, offset, node, offset];
    }
    // Whether a range's end may move into a child: a text, or an element with content that is edited.
    function enters(child) {
      if (!child || isUnit(child)) return false;
      return isText(child) || (isElement(child) && !!FIRST(child) && isEditable(child));
    }
    // A range's ends moved into the text they stand beside, as the browsers report the target of a selection; white space that
    // shows nothing is passed over, and what is not edited is left outside.
    function deep(points) {
      var t = [points[0], points[1], points[2], points[3]], child, range;
      while (isElement(t[0]) && enters(child = shownFrom(childAt(t[0], t[1]), true))) { t[0] = child; t[1] = 0; }
      while (isElement(t[2]) && enters(child = shownFrom(childAt(t[2], t[3] - 1), false))) {
        t[2] = child;
        t[3] = isText(child) ? length(child) : index(LAST(child)) + 1;
      }
      // Ends that passed each other (a selection of white space alone) stay where they were.
      range = CREATE_RANGE(OWNER(t[0]));
      SET_START(range, t[0], t[1]);
      SET_END(range, t[2], t[3]);
      return START_NODE(range) === t[0] && START_OFFSET(range) === t[1] ? t : points;
    }
    // A range's ends moved out of the middle of a surrogate pair.
    function whole(t) {
      if (isText(t[0]) && splits(DATA(t[0]), t[1])) t[1]--;
      if (isText(t[2]) && splits(DATA(t[2]), t[3])) t[3]++;
      return t;
    }
    // Moves a boundary inside an element deleted whole that holds nothing (a br, a picture), where no text can stand, out before
    // it, or after it for one past its start.
    function outside(host, t, i) {
      var node = t[i];
      if (node === host || !isUnit(node) || FIRST(node) || !PARENT(node)) return;
      t[i + 1] = index(node) + (t[i + 1] > 0 ? 1 : 0);
      t[i] = PARENT(node);
    }
    // The range an edit of the host reaches, [start, offset, end, offset]; null when the selection is not the host's.
    function plan(host, kind) {
      var points = SELECTION.points(g.document), at;
      // A focused host with no selection takes the edit at its start.
      if (!points) {
        if (kind === CUT) return null;
        at = canonical(host, host, 0);
        SELECTION.put(g.document, at[0], at[1]);
        points = SELECTION.points(g.document);
        if (!points) return null;
      }
      if (!editableAt(host, points[0]) || !editableAt(host, points[2])) return null;
      points = [points[0], points[1], points[2], points[3]];
      outside(host, points, 0);
      outside(host, points, 2);
      if (points[0] !== points[2] || points[1] !== points[3]) return whole(deep(points));
      if (kind === CUT) return null;
      at = canonical(host, points[0], points[1]);
      // A caret in the middle of a surrogate pair goes after it, and one in a run of white space where the run is drawn.
      if (isText(at[0])) {
        if (splits(DATA(at[0]), at[1])) at = [at[0], at[1] + 1];
        at = [at[0], represent(host, at[0], at[1])];
      }
      if (kind === INSERT || kind === PARAGRAPH || kind === LINE_BREAK || kind === PASTE || kind >= BOLD) return [at[0], at[1], at[0], at[1]];
      if (kind === WORD_BACKWARD || kind === WORD_FORWARD) return wordDeletion(host, at[0], at[1], kind === WORD_FORWARD);
      return deletion(host, at[0], at[1], kind === FORWARD);
    }
    // Where a deletion by a word stops at the latest, going from a caret over the texts of its block, the first character it
    // takes being one: before what is no text (a br, a picture, a field, what is not edited), at the block's edge, and going
    // forward before a kept line break that only white space leads to.  White space that runs into such a thing takes the
    // thing with it (a line break going forward excepted), and so does a word that touches a thing not edited; the stop is
    // then taken whole.  Gives {at, taken}, or null when the word ends first, at the boundary named.
    function wordStop(host, one, forward, to) {
      var node = one[0], from = forward ? one[1] : one[3], passed = '', data, cut, next, i;
      for (;;) {
        data = DATA(node);
        if (forward && REGEXP_TEST(KEPT, style(PARENT(node)).whiteSpace)) {
          cut = STRING_INDEX_OF(data, '\n', from);
          if (cut >= 0 && passed.length + cut > from && REGEXP_TEST(SPACES, passed + STRING_SLICE(data, from, cut))) return { __proto__: null, at: [node, cut], taken: false };
        }
        passed += forward ? STRING_SLICE(data, from) : STRING_SLICE(data, 0, from);
        if (to && node === to[0] && (forward ? to[1] < data.length : to[1] > 0)) return null;
        next = adjacent(host, node, forward ? data.length : 0, forward, true);
        if (!next || !isText(next)) break;
        if (to && node === to[0]) return null;
        node = next;
        from = forward ? 0 : length(next);
      }
      // The character of the last text that touches what stopped the walk.
      data = DATA(node);
      i = forward ? clusterBefore(data, data.length) : 0;
      if (next && (REGEXP_TEST(SPACES, passed) ? !(forward && isBreak(next)) : !isEditable(next) && REGEXP_TEST(WORDY, STRING_SLICE(data, i)))) {
        i = index(next);
        if (forward) return { __proto__: null, at: [PARENT(next), i + 1], taken: true };
        // The range starts at the end of the text before the thing, so that a space left there is drawn again.
        node = adjacent(host, PARENT(next), i, false);
        return { __proto__: null, at: node && isText(node) ? [node, length(node)] : [PARENT(next), i], taken: true };
      }
      return { __proto__: null, at: [node, forward ? length(node) : 0], taken: false };
    }
    // Whether a boundary comes no later in the document than another.
    function ordered(host, a, b) {
      var range = CREATE_RANGE(OWNER(host));
      SET_START(range, a[0], a[1]);
      SET_END(range, b[0], b[1]);
      return START_NODE(range) === a[0] && START_OFFSET(range) === a[1];
    }
    // The range a deletion by a word takes from a caret: to where Control and an arrow would move it, stopped where
    // wordStop says.  What one character's deletion takes is taken alone where it is no part of one text (a join of lines,
    // or a thing taken whole).
    function wordDeletion(host, node, offset, forward) {
      var one = deletion(host, node, offset, forward), to, t, stop;
      if (one[0] !== one[2] || !isText(one[0]) || one[1] === one[3] || !SELECTION.modify) return one;
      to = SELECTION.modify(g.document, node, offset, node, offset, forward ? 'forward' : 'backward', 'word', null);
      t = to && to.focus;
      stop = wordStop(host, one, forward, t);
      if (stop && (stop.taken || !t || (forward ? !ordered(host, t, stop.at) : !ordered(host, stop.at, t)))) t = stop.at;
      if (!t || !editableAt(host, t[0]) || (t[0] === node && t[1] === offset)) return one;
      return whole(deep(forward ? [node, offset, t[0], t[1]] : [t[0], t[1], node, offset]));
    }

    // Whether a text's line breaks are drawn as lines (they have no width, but the lines have their height).
    function broken(node) { return REGEXP_TEST(KEPT, style(PARENT(node)).whiteSpace) && REGEXP_TEST(LINE, DATA(node)); }
    // Whether an element holds anything drawn.
    function filled(element) {
      var c;
      for (c = FIRST(element); c; c = NEXT(c)) {
        if (isText(c)) { if (length(c) > 0 && (drawn(c) || broken(c))) return true; continue; }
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
        pull(node);
        point = [parent, i];
        node = parent;
      }
      return point;
    }
    // Takes out the inline element with nothing to show that stands just before a caret in an element (a <b></b>, a custom
    // element with nothing in it), which Backspace removes before what is drawn; gives the caret's boundary then, or null when
    // there is none.  What is drawn, a text, a line break, a picture, a block, what is not edited and what is deleted whole stay.
    function takeEmpty(host, at) {
      var node = at[0], offset = at[1], child;
      if (!isElement(node) || offset < 1) return null;
      child = childAt(node, offset - 1);
      if (!child || !isElement(child) || !isEditable(child) || isUnit(child) || REPLACED[NAME(child)] === 1) return null;
      // An empty element with a width of its own (its padding, its shadow tree) is drawn and stays.
      if (style(child).display !== 'inline' || filled(child) || BOUNDS(child).width > 0) return null;
      pull(child);
      if (PARENT(child)) return null;
      return [node, offset - 1];
    }
    // Before Backspace, takes out the empty inline elements just before the caret, and tells whether there were any.
    function takeEmpties(host) {
      var points = SELECTION.points(g.document), at, next, taken = false;
      if (!points || points[0] !== points[2] || points[1] !== points[3] || !editableAt(host, points[0])) return false;
      at = [points[0], points[1]];
      while ((next = takeEmpty(host, at))) {
        at = next;
        taken = true;
      }
      if (taken) SELECTION.put(g.document, at[0], at[1]);
      return taken;
    }
    // A line that lost all it held keeps its height with a line break, as does the empty line after one.
    function holdLine(host, node, offset) {
      var block = isElement(node) ? node : PARENT(node), br, before, after, text = null;
      // A kept line break just before the boundary, with nothing after, opened a line that a line break must hold.
      if (isText(node)) {
        if (offset > 0 && DATA(node)[offset - 1] === '\n') text = node;
      } else {
        before = childAt(node, offset - 1);
        if (before && isText(before) && DATA(before)[length(before) - 1] === '\n') text = before;
      }
      if (text && REGEXP_TEST(KEPT, style(PARENT(text)).whiteSpace) && nothing(host, node, offset, true)) {
        br = CREATE_ELEMENT(OWNER(host), 'br');
        put(PARENT(text), br, NEXT(text));
        return [PARENT(text), index(text) + 1];
      }
      while (block !== host && !isBlock(block)) block = PARENT(block);
      if (!filled(block)) {
        br = CREATE_ELEMENT(OWNER(host), 'br');
        put(block, br, null);
        return [block, 0];
      }
      if (isElement(node)) {
        before = adjacent(host, node, offset, false);
        after = adjacent(host, node, offset, true);
        if (isBreak(before) && !after) put(node, CREATE_ELEMENT(OWNER(host), 'br'), childAt(node, offset));
      }
      return [node, offset];
    }
    // Keeps the white space around a change drawn as typed: a run of spaces alternates no-break spaces and spaces, and ends
    // with a no-break space where a space would collapse (not in white space that is kept as written).
    function rebalance(host, node, from, to) {
      var data, size, s, e, near, first = false, last = false, part, out, a, b;
      if (!isText(node) || REGEXP_TEST(KEPT, style(PARENT(node)).whiteSpace)) return;
      data = DATA(node);
      size = data.length;
      for (s = from; s > 0 && isSpace(data[s - 1]); s--);
      for (e = to; e < size && isSpace(data[e]); e++);
      // A space at the start (the end) of its line, or next to another space, needs to be a no-break space.
      if (s === 0 && e > 0 && isSpace(data[0])) {
        near = adjacent(host, node, 0, false);
        first = !near || isBreak(near) || (isText(near) && DATA(near)[length(near) - 1] === ' ');
      }
      if (e === size && s < size && isSpace(data[size - 1])) {
        near = adjacent(host, node, size, true);
        last = !near || isBreak(near) || (isText(near) && DATA(near)[0] === ' ');
      }
      part = STRING_SLICE(data, s, e);
      out = spaced(part, first, last);
      if (out === part) return;
      // One write for all of it, of what differs alone: each write costs as much as the whole text.
      for (a = 0; part[a] === out[a]; a++);
      for (b = part.length; part[b - 1] === out[b - 1]; b--);
      write(node, s + a, b - a, STRING_SLICE(out, a, b));
    }
    function isSpace(c) { return c === ' ' || c === NBSP; }
    // The part of a text with its runs of spaces as rebalance writes them; first (last) says that a space at its start (end)
    // would collapse there.
    function spaced(part, first, last) {
      var size = part.length, out = '', done = 0, i = 0, a, k, run;
      while (i < size) {
        if (!isSpace(part[i])) { i++; continue; }
        for (a = i, run = ''; i < size && isSpace(part[i]); i++) run += (i - a) % 2 === 0 ? NBSP : ' ';
        k = i - a;
        if (k === 1 && !(first && a === 0) && !(last && i === size)) run = ' ';
        if (last && i === size) run = STRING_SLICE(run, 0, k - 1) + NBSP;
        if (run === STRING_SLICE(part, a, i)) continue;
        out += STRING_SLICE(part, done, a) + run;
        done = i;
      }
      return done === 0 ? part : out + STRING_SLICE(part, done);
    }
    // Whether an element that shows no text still holds what keeps it: an element that is not edited, or one with a box of its
    // own, as an icon has.
    function holds(element) {
      var c, box;
      for (c = FIRST(element); c; c = NEXT(c)) {
        if (!isElement(c)) continue;
        if (!isEditable(c)) return true;
        box = BOUNDS(c);
        if (box.width > 0 || (style(c).display !== 'inline' && box.height > 0)) return true;
        if (holds(c)) return true;
      }
      return false;
    }
    // A boundary after the page's own code ran during a change (a custom element's callback), its offset kept within the node;
    // null when it is no longer in the host.
    function held(host, node, offset) {
      var size = 0, c;
      if (!within(host, node)) return null;
      if (isText(node)) size = length(node);
      else for (c = FIRST(node); c; c = NEXT(c)) size++;
      return [node, offset < size ? offset : size];
    }
    // Takes out what a deletion emptied at the far end of a range: texts, inline elements and blocks, up to what holds its
    // start; a table cell keeps its line.
    function clearEnd(host, node, start) {
      var parent;
      while (node !== host && within(host, node) && !within(node, start)) {
        if (isText(node)) {
          if (length(node) !== 0) break;
        } else {
          if (!isElement(node) || isUnit(node) || !isEditable(node) || filled(node) || holds(node)) break;
          if (CELLS[style(node).display] === 1) {
            put(node, CREATE_ELEMENT(OWNER(host), 'br'), null);
            break;
          }
        }
        parent = PARENT(node);
        pull(node);
        node = parent;
      }
    }
    // The text a text put at a boundary of the host goes in: the one there, else the one beside it, else an empty one made there.
    function textAt(host, node, offset) {
      var near, made;
      if (isText(node)) return [node, offset];
      near = childAt(node, offset - 1);
      if (near && isText(near)) return [near, length(near)];
      near = childAt(node, offset);
      if (near && isText(near)) return [near, 0];
      made = CREATE_TEXT(OWNER(host), '');
      put(node, made, near);
      return [made, 0];
    }
    // Whether a text ends with a line break that is drawn as one.
    function endsLine(node) {
      return isText(node) && DATA(node)[length(node) - 1] === '\n' && broken(node);
    }
    // Whether a boundary is where its line opens: at the block's start, after a line break, or after a kept line break.
    function opened(host, node, offset) {
      var near;
      if (isText(node) && offset > 0) return DATA(node)[offset - 1] === '\n' && broken(node);
      near = adjacent(host, node, offset, false, true);
      return !near || isBreak(near) || endsLine(near);
    }
    // What held an empty line open goes now that the line has the text put up to an offset: the block's last line break, or the
    // block's last kept line break.
    function release(host, node, end) {
      var br, near;
      if (end === length(node)) {
        br = NEXT(node);
        if (isBreak(br) && nothing(host, PARENT(br), index(br) + 1, true)) pull(br);
        else if (br && isText(br) && DATA(br) === '\n' && broken(br) && nothing(host, br, 1, true)) write(br, 0, 1, '');
      } else if (length(node) === end + 1 && DATA(node)[end] === '\n' && broken(node) && nothing(host, node, end + 1, true)) {
        write(node, end, 1, '');
      }
    }
    // Moves a typing boundary out of an <a href> when it sits at the link's edge (or in one emptied at the block's start).
    function isLink(node) { return isElement(node) && NAME(node) === 'a' && HAS_ATTR(node, 'href'); }
    function exitLink(host, node, offset, collapsed) {
      var start, end, cur, parent, link = null, after = false;
      if (isText(node)) { start = offset === 0; end = offset === length(node); }
      else if (isElement(node)) { start = !shownFrom(childAt(node, offset - 1), false); end = !shownFrom(childAt(node, offset), true); }
      else return [node, offset];
      if (!start && !end) return [node, offset];
      for (cur = node; cur && cur !== host; cur = parent) {
        if (isBlock(cur)) break;
        if (isLink(cur)) { link = cur; after = !start; }
        parent = PARENT(cur);
        if (!parent || parent === host) break;
        if (start && shownFrom(PREVIOUS(cur), false)) start = false;
        if (end && shownFrom(NEXT(cur), true)) end = false;
        if (!start && !end) break;
      }
      if (!link) return [node, offset];
      if (collapsed) return [PARENT(link), index(link) + (after ? 1 : 0)];
      if (!filled(link) && nothing(host, PARENT(link), index(link), false)) return prune(host, node) || [PARENT(link), index(link)];
      return [node, offset];
    }
    // Puts text at a boundary of the host, in a text there when there is one; gives the boundary after it.
    function insert(host, node, offset, text) {
      var at = textAt(host, node, offset), end, t, open;
      node = at[0];
      t = [node, at[1], node, at[1]];
      squeeze(host, t, 0);
      offset = t[1];
      open = opened(host, node, offset);
      write(node, offset, 0, text);
      end = offset + text.length;
      rebalance(host, node, offset, end);
      if (open) release(host, node, end);
      return [node, end];
    }
    // What a range a deletion takes is (TABLE, UNIT or 0), its fifth place; 0 for a range of the four ends alone.
    function taken(t) { return t.length > 4 ? t[4] : 0; }
    // Takes a range out of the host and joins the line after it to the line before it: what stays around it keeps the white
    // space it showed, and what it emptied goes.  The range's start moves to where an edit goes on; joined says that what is
    // left of the text after it is drawn beside other space now.
    function erase(host, t, joined) {
      var last, end, a, b, cells, front, keep, up, display, what = taken(t);
      squeeze(host, t, 2);
      squeeze(host, t, 0);
      squeezeBeside(host, t[0], t[1], false);
      squeezeBeside(host, t[2], t[3], true);
      last = t[2];
      // What is looked at before anything goes: the blocks of the two ends and which of them is to stay.
      a = EDITING.blockOf(host, t[0]);
      b = EDITING.blockOf(host, t[2]);
      cells = what === TABLE || EDITING.cellOf(host, t[0]) === EDITING.cellOf(host, t[2]);
      // A block inside the start's own, as one after bare lines, is not taken into a line that opened after a line break either.
      front = nothing(host, t[0], t[1], false) || (within(a, b) && opened(host, t[0], t[1]));
      keep = !within(a, b) && !within(b, a) && !EDITING.marked(host, a, b) && EDITING.marked(host, b, a);
      display = style(a).display;
      if (what === TABLE || CELLS[display] === 1 || display === 'table-caption') keep = false;
      end = EDITING.clear(host, t);
      // A thing taken whole joins nothing.
      if (what === UNIT) {
        clearEnd(host, t[0], t[5]);
        return;
      }
      // The edit goes on where the selection began, unless the page's own code took that out of the host meanwhile.
      if (!within(host, t[0])) {
        t[0] = end[0];
        t[1] = end[1];
      }
      if (a === b || !cells || !within(host, a) || !within(host, b)) {
        clearEnd(host, last, t[0]);
        // White space at the start of what is left after the range is drawn again where it now stands beside other space.
        if (joined && last !== t[0] && within(host, last) && isText(last)) rebalance(host, last, 0, 0);
        return;
      }
      // Where the range began at its line's start and the line it ended in has something left, one block may stay whole.
      end = held(host, end[0], end[1]);
      if (end && front && what !== TABLE && !nothing(host, end[0], end[1], true)) {
        // A block that holds the other, or that has something of its own before the range, is not taken apart.
        if (within(a, b) || filled(a) || holds(a)) prune(host, t[0]);
        else if (keep) {
          up = PARENT(a);
          pull(a);
          clearEnd(host, up, end[0]);
        } else {
          EDITING.join(host, t, a, b, last);
          return;
        }
        end = held(host, end[0], end[1]);
        if (end) {
          t[0] = end[0];
          t[1] = end[1];
        }
        return;
      }
      EDITING.join(host, t, a, b, last);
    }
    // What a deletion leaves at its boundary: the empty elements gone, the line and the spaces kept; the caret's boundary, or
    // null when the page's own code took it out of the host.
    function tidy(host, node, offset) {
      var point = prune(host, node), at, near;
      if (point) { node = point[0]; offset = point[1]; }
      at = held(host, node, offset);
      if (!at) return null;
      // The spaces of two texts that meet here are written so that both stay drawn, the later one's first.
      near = touched(host, at[0], at[1], true);
      if (near) rebalance(host, near, 0, 0);
      near = touched(host, at[0], at[1], false);
      if (near) rebalance(host, near, length(near), length(near));
      rebalance(host, at[0], at[1], at[1]);
      at = holdLine(host, at[0], at[1]);
      // A line among the blocks of its own block, emptied, keeps its place.
      if (point && nothing(host, at[0], at[1], false) && nothing(host, at[0], at[1], true)) put(at[0], CREATE_ELEMENT(OWNER(host), 'br'), childAt(at[0], at[1]));
      return canonical(host, at[0], at[1]);
    }
    // Removes <style> elements from a detached parsed fragment so inserted markup cannot inject style rules.
    function stripStyle(node) {
      var c = FIRST(node), next;
      while (c) {
        next = NEXT(c);
        if (isElement(c)) {
          if (NAME(c) === 'style') pull(c);
          else stripStyle(c);
        }
        c = next;
      }
    }
    // Tells whether a detached container holds any block-level HTML element among its direct children.
    function hasBlock(container) {
      var c;
      for (c = FIRST(container); c; c = NEXT(c)) {
        if (isElement(c) && BLOCK_TAGS[NAME(c)] === 1) return true;
      }
      return false;
    }
    // Finds the caret boundary right after the last inserted node.
    function caretAfter(host, last) {
      var cur = last, tail;
      if (!last || !within(host, last)) return null;
      while (cur && isElement(cur) && !isUnit(cur) && NAME(cur) !== 'script') {
        tail = LAST(cur);
        if (!tail) break;
        cur = tail;
      }
      if (isText(cur)) return [cur, length(cur)];
      if (PARENT(cur)) return [PARENT(cur), index(cur) + 1];
      return null;
    }
    // Parses HTML markup in a detached container (scripts stay marked already-started) and inserts it at the selection.
    function insertHtml(host, html) {
      var t = plan(host, INSERT), collapsed, box, txt, at, node, offset, parent, before, tail, block, d, child, last = null, caret;
      placed = null;
      if (!t) return false;
      collapsed = t[0] === t[2] && t[1] === t[3];
      box = CREATE_ELEMENT(OWNER(host), 'div');
      PUT_MARKUP(box, html);
      stripStyle(box);
      if (EDITING.plain && EDITING.plain(host)) {
        txt = TEXT_CONTENT(box);
        if (!collapsed) erase(host, t, txt === '');
        at = held(host, t[0], t[1]);
        if (!at) return true;
        if (txt !== '') at = insert(host, at[0], at[1], txt);
        else if (!collapsed) at = tidy(host, at[0], at[1]);
        if (at) SELECTION.put(g.document, at[0], at[1]);
        return true;
      }
      if (!collapsed) erase(host, t, !FIRST(box));
      at = held(host, t[0], t[1]);
      if (!at) return true;
      if (!FIRST(box)) {
        if (!collapsed) at = tidy(host, at[0], at[1]);
        if (at) SELECTION.put(g.document, at[0], at[1]);
        return true;
      }
      node = at[0];
      offset = at[1];
      block = EDITING.blockOf(host, node);
      if (hasBlock(box) && block !== host && within(host, block) && PARENT(block)) {
        d = EDITING.divide(host, block, node, offset, function (e) { return EDITING.shell(e, true); });
        if (d && PARENT(d.line)) {
          parent = PARENT(d.line);
          before = d.line;
          while ((child = FIRST(box))) {
            if (!put(parent, child, before)) break;
            last = child;
          }
          if (within(host, block) && !filled(block)) pull(block);
          if (within(host, d.line) && !filled(d.line)) pull(d.line);
          caret = caretAfter(host, last);
          if (caret) SELECTION.put(g.document, caret[0], caret[1]);
          return true;
        }
      }
      if (isText(node)) {
        if (offset === 0) {
          parent = PARENT(node);
          before = node;
        } else if (offset >= length(node)) {
          parent = PARENT(node);
          before = NEXT(node);
        } else {
          tail = CREATE_TEXT(OWNER(host), STRING_SLICE(DATA(node), offset));
          write(node, offset, length(node) - offset, '');
          put(PARENT(node), tail, NEXT(node));
          parent = PARENT(node);
          before = tail;
        }
      } else {
        parent = node;
        before = childAt(node, offset);
      }
      while ((child = FIRST(box))) {
        if (!put(parent, child, before)) break;
        last = child;
      }
      caret = caretAfter(host, last);
      if (caret) SELECTION.put(g.document, caret[0], caret[1]);
      return true;
    }
    // Puts a pasted text in place of what is selected: each run of characters is inserted, and each line break (CR LF, CR or
    // LF) splits the paragraph (a heading stays a heading and no list is left), or breaks the line in plain text.  Once a line
    // stands by itself, the lines after it that come out as it did are put in all at once (EDITING.pasteLines), as each edit
    // costs more the more the host holds.  It stops when the selection is the host's no longer; true when anything changed.
    function paste(host, text) {
      var changed = false, from = 0, end, line = '';
      while (from < text.length) {
        for (end = from; end < text.length && text[end] !== '\n' && text[end] !== '\r'; end++);
        if (end > from) {
          line = STRING_SLICE(text, from, end);
          if (!apply(host, INSERT, line)) return changed;
          from = end;
        } else {
          if (!apply(host, PARAGRAPH, '', true)) return changed;
          from += text[from] === '\r' && from + 1 < text.length && text[from + 1] === '\n' ? 2 : 1;
          if (line !== '') from = EDITING.pasteLines(host, text, from, line);
          line = '';
        }
        changed = true;
      }
      return changed;
    }
    // Makes an edit: replaces what is selected (or what the key takes) with the text, or splits the paragraph or breaks the line
    // there (as a pasted line is split when pasted says so), keeps the line and places the caret; false when nothing changed.
    function apply(host, kind, text, pasted) {
      var t, at, after, collapsed, wanted, emptied = false, split = kind === PARAGRAPH || kind === LINE_BREAK;
      if (kind === INSERT_HTML) return insertHtml(host, text);
      if (kind === PASTE) return paste(host, text);
      if (kind === PASTE_HTML || kind === PASTE_HTML_ALONE) return EDITING.pasteHtml ? EDITING.pasteHtml(host, text, kind === PASTE_HTML_ALONE) : false;
      // The formatting of the selection (editing-format), which places the selection itself.
      if (kind >= BOLD && kind <= STRIKE) {
        t = plan(host, kind);
        placed = null;
        if (!t || !EDITING.format) return false;
        return EDITING.format(host, kind, t);
      }
      // The empty inline elements before the caret go first, which is an edit whether or not Backspace then finds more.
      if (kind === BACKWARD) emptied = takeEmpties(host);
      t = plan(host, kind);
      placed = null;
      if (!t) return emptied;
      collapsed = t[0] === t[2] && t[1] === t[3];
      if (collapsed && (kind === BACKWARD || kind === WORD_BACKWARD)) {
        // A join of lines takes no text whose format could be held, and lets go of what was held.
        if (EDITING.forget) EDITING.forget();
        at = EDITING.start(host, t[0], t[1]);
        if (at) SELECTION.put(g.document, at[0], at[1]);
        return emptied || at !== undefined;
      }
      if (collapsed && kind !== INSERT && !split) return false;
      if (collapsed && kind === INSERT && text === '') return false;
      // What the text typed next is to be formatted as, read before the texts, and their elements, are taken out.
      wanted = EDITING.wanted ? EDITING.wanted(host, t) : null;
      after = taken(t) === UNIT ? childAt(t[5], t[6]) : null;
      if (!collapsed) erase(host, t, kind !== INSERT || text === '');
      if (!collapsed && taken(t) === UNIT) {
        // The caret stays where it was, before the node that followed it; the thing taken whole may have stood before it.
        if (after && PARENT(after) === t[5]) at = held(host, t[5], index(after));
        else at = held(host, t[5], t[5] === t[0] && t[6] > t[1] ? t[6] - 1 : t[6]);
        if (at) SELECTION.put(g.document, at[0], at[1]);
        return true;
      }
      at = held(host, t[0], t[1]);
      if (!at) return true;
      if (split) {
        // A line emptied by taking out the selection gets its line break before it is split.
        if (!collapsed) at = tidy(host, at[0], at[1]);
        if (at) at = kind === PARAGRAPH ? EDITING.paragraph(host, at[0], at[1], pasted) : EDITING.lineBreak(host, at[0], at[1]);
      } else if (kind === INSERT && text === '') {
        at = tidy(host, at[0], at[1]);
      } else if (kind === INSERT) {
        at = exitLink(host, at[0], at[1], collapsed);
        placed = at = insert(host, at[0], at[1], text);
        // The composed text is found by placed, so it is set to the boundary after the formatted text.
        if (wanted) placed = at = EDITING.dress(host, at, text.length, wanted);
      } else at = tidy(host, at[0], at[1]);
      if (at) SELECTION.put(g.document, at[0], at[1]);
      // An edit that typed no text holds the format for the caret it left (after the caret is put there).
      if (wanted && at && (kind !== INSERT || text === '')) EDITING.expect(host, wanted);
      return true;
    }

    // Whether two texts are the same, a no-break space standing for the space it may be written as.
    function alike(a, b) {
      var i;
      if (a.length !== b.length) return false;
      for (i = 0; i < a.length; i++) if (a[i] !== b[i] && !(REGEXP_TEST(SPACE, a[i]) && REGEXP_TEST(SPACE, b[i]))) return false;
      return true;
    }
    // The node after a node in the host's tree order; null at the host's end.
    function follow(host, node) {
      var c = isElement(node) ? FIRST(node) : null;
      if (c) return c;
      while (node && node !== host) {
        c = NEXT(node);
        if (c) return c;
        node = PARENT(node);
      }
      return null;
    }
    // The boundary after a count of characters of the host's text; where two texts meet, forward takes the later one.
    function locate(host, count, forward) {
      var node = follow(host, host), size;
      for (; node; node = follow(host, node)) {
        if (!isText(node)) continue;
        size = length(node);
        if (count < size || (!forward && count === size)) return [node, count];
        count -= size;
      }
      return null;
    }
    // A Range of the four ends.
    function rangeOf(host, t) {
      var r = CREATE_RANGE(OWNER(host));
      SET_START(r, t[0], t[1]);
      SET_END(r, t[2], t[3]);
      return r;
    }
    // Keeps where the composed text stands after a change of this part, and tells the engine, which underlines it.
    function keep(host, t) {
      var r = rangeOf(host, t);
      composition = { __proto__: null, host: host, range: r, content: TEXT_CONTENT(host),
          at: RANGE_TEXT(rangeOf(host, [host, 0, t[0], t[1]])).length, size: RANGE_TEXT(r).length };
      native.compositionChanged(r);
    }
    function drop() {
      composition = null;
      native.compositionChanged(null);
    }
    // Where the composed text stands now, [start, offset, end, offset], or null when the page took it away.  Its Range follows the
    // page's changes; one the page emptied (a text node replaced by another) is found again only while the host's text is just as
    // it was left, so no other text is ever taken for it.
    function standing(host) {
      var c = composition, t, a, b;
      if (!c || c.host !== host) return null;
      t = [START_NODE(c.range), START_OFFSET(c.range), END_NODE(c.range), END_OFFSET(c.range)];
      if ((t[0] !== t[2] || t[1] !== t[3]) && editableAt(host, t[0]) && editableAt(host, t[2])) return t;
      if (!alike(TEXT_CONTENT(host), c.content)) return null;
      a = locate(host, c.at, true);
      b = locate(host, c.at + c.size, false);
      if (!a || !b || !editableAt(host, a[0]) || !editableAt(host, b[0])) return null;
      return [a[0], a[1], b[0], b[1]];
    }
    // What an update of the composition replaces: the text composed, selected first as the browsers have it, or what is selected
    // when there is none; null when the selection is not the host's.
    function composingTarget(host, first) {
      var t;
      if (first) composition = null;
      t = standing(host);
      if (!t) return plan(host, INSERT);
      SELECTION.span(g.document, t[0], t[1], t[2], t[3]);
      return t;
    }
    // Writes new composed text where the old stands; its ends, or null when the page's own code took the place away.
    function replaceText(host, t, text) {
      var at, end;
      if (t[0] === t[2] && isText(t[0])) {
        write(t[0], t[1], t[3] - t[1], text);
        rebalance(host, t[0], t[1], t[1] + text.length);
        return [t[0], t[1], t[0], t[1] + text.length];
      }
      // The page split the text over several nodes.
      EDITING.clear(host, t);
      at = held(host, t[0], t[1]);
      if (!at) return null;
      end = insert(host, at[0], at[1], text);
      return [end[0], end[1] - text.length, end[0], end[1]];
    }
    // Puts the text an input method composes into the host in place of the text it composed before (of what is selected, the first
    // time, or when the page took that away), with its cursor from begin to cursor; no text takes it out.  With no cursor the
    // text is committed: the caret stands at begin and nothing is composed any more.  false when nothing changed.
    function compose(host, text, begin, cursor) {
      var t = standing(host), over = cursor === undefined, a, b;
      if (over) cursor = begin;
      if (text === '') {
        if (!t) { drop(); return false; }
        SELECTION.span(g.document, t[0], t[1], t[2], t[3]);
        drop();
        return apply(host, BACKWARD, '');
      }
      if (!t) {
        composition = null;
        if (!apply(host, INSERT, text)) return false;
        if (!placed) { drop(); return true; }
        t = [placed[0], placed[1] - text.length, placed[0], placed[1]];
      } else if (!alike(RANGE_TEXT(rangeOf(host, t)), text)) {
        t = replaceText(host, t, text);
        if (!t) { drop(); return true; }
      }
      keep(host, t);
      if (t[0] === t[2]) {
        a = [t[0], t[1] + begin];
        b = [t[0], t[1] + cursor];
      } else {
        a = locate(host, composition.at + begin, begin < composition.size);
        b = locate(host, composition.at + cursor, cursor < composition.size);
      }
      if (a && b) SELECTION.span(g.document, a[0], a[1], b[0], b[1]);
      if (over) drop();
      return true;
    }

    // The bytes of a text in UTF-8, a no-break space counting as the space an input method typed.
    function bytes(text) {
      var n = 0, i, c;
      for (i = 0; i < text.length; i++) {
        c = text[i];
        n += c < '\x80' || c === NBSP ? 1 : c < '\u0800' || (c >= '\uD800' && c <= '\uDFFF') ? 2 : 3;
      }
      return n;
    }
    // The boundary an input method's deletion of a count of UTF-8 bytes reaches from a boundary, a character at a time; it stops
    // at what is deleted whole and at the block's edge.
    function reach(host, node, offset, forward, count) {
      var t;
      while (count > 0) {
        t = deletion(host, node, offset, forward);
        if (t[0] !== t[2] || !isText(t[0]) || t[1] === t[3]) break;
        count -= bytes(STRING_SLICE(DATA(t[0]), t[1], t[3]));
        node = t[0];
        offset = forward ? t[3] : t[1];
      }
      return [node, offset];
    }
    // What an input method's deletion around the caret reaches, [from, the start and end of what it keeps or takes, to]: around
    // the composed text while there is one, else around what is selected; null when there is nothing.
    function around(host, before, after, composing) {
      var t = composing ? standing(host) : null, from, to;
      if (!t) t = plan(host, INSERT);
      if (!t) return null;
      from = before > 0 ? reach(host, t[0], t[1], false, before) : [t[0], t[1]];
      to = after > 0 ? reach(host, t[2], t[3], true, after) : [t[2], t[3]];
      return { __proto__: null, from: from, held: t, to: to };
    }
    function reached(a, composing) {
      var t = a.held;
      return a.from[0] !== t[0] || a.from[1] !== t[1] || a.to[0] !== t[2] || a.to[1] !== t[3] || (!composing && (t[0] !== t[2] || t[1] !== t[3]));
    }
    // Makes an input method's deletion around the caret; the composed text, or with none composed the whole of what is reached,
    // is what goes or stays.  false when nothing changed.
    function removeAround(host, before, after, composing) {
      var a = around(host, before, after, composing), t, at;
      if (!a || !reached(a, composing)) return false;
      t = a.held;
      if (composing && standing(host)) {
        // Its Range is made anew first, as the page may have replaced the nodes it was in.
        keep(host, t);
        // Each side of the composed text apart, the later one first, so that the earlier one's places hold.
        if (a.to[0] !== t[2] || a.to[1] !== t[3]) erase(host, [t[2], t[3], a.to[0], a.to[1]], false);
        if (a.from[0] !== t[0] || a.from[1] !== t[1]) erase(host, [a.from[0], a.from[1], t[0], t[1]], false);
        t = [START_NODE(composition.range), START_OFFSET(composition.range), END_NODE(composition.range), END_OFFSET(composition.range)];
        if (t[0] !== t[2] || t[1] !== t[3]) keep(host, t);
        return true;
      }
      t = [a.from[0], a.from[1], a.to[0], a.to[1]];
      erase(host, t, true);
      at = held(host, t[0], t[1]);
      if (at) at = tidy(host, at[0], at[1]);
      if (at) SELECTION.put(g.document, at[0], at[1]);
      return true;
    }

    // Moves the caret (or with extend the selection's focus) as an arrow, Home, End or a page key does, alone or with Control; false when the selection is not the host's.
    function move(host, kind, extend) {
      var points = SELECTION.points(g.document), focus, turned;
      if (!points || !editableAt(host, points[0]) || !editableAt(host, points[2])) return false;
      focus = SELECTION.focus(g.document);
      turned = TURNED[style(isElement(focus) ? focus : PARENT(focus)).writingMode];
      if (turned) kind = turned[kind];
      SELECTION.move(g.document, extend ? 'extend' : 'move', MOVES[kind][0], MOVES[kind][1]);
      return true;
    }
    // Makes an edit, a composition or an input method's deletion, the history recording its changes of the DOM.
    function record(what, host, kind, data, extra) {
      var frame = UNDO.begin(host);
      try {
        if (what === APPLY) return apply(host, kind, data);
        if (what === COMPOSE) return compose(host, data, kind, extra);
        return removeAround(host, kind, data, extra);
      } finally {
        if (what === APPLY) UNDO.end(frame, kind, data, false);
        else if (what === COMPOSE) UNDO.end(frame, EDIT_COMPOSE, data, extra === undefined || data === '');
        else UNDO.end(frame, EDIT_AROUND, '', extra);
      }
    }
    // Makes a move of the selection for a key; one that moved closes the history's open entry.
    function moved(host, kind, extend) {
      var from = SELECTION.ends(g.document), to, result;
      UNDO.hold(1);
      try { result = move(host, kind, extend); } finally { UNDO.hold(-1); }
      to = SELECTION.ends(g.document);
      if (from && to && !SELECTION.same(from, to)) UNDO.moved();
      return result;
    }
    // What the engine asks of an editing host (bind_editing_target, _apply, _move, _composing_target, _compose and _around),
    // and the start node of a range it gave (_range_start).  The undo of the window's edits (editing-undo.js) is asked here too:
    // a note of an edit, whose host is the control, data the offset and extra the units removed (bind_undo_note), the next
    // element of the history and its restoring (bind_undo_next, bind_undo_apply).
    native.setEditingHook(function (what, host, kind, data, extra, inserted, start, end, backward, serial, open) {
      var t, a;
      if (what === NOTE) return UNDO.note(host, kind, data, extra, inserted, start, end, backward, serial, open);
      if (what === HISTORY) return UNDO.next(host, kind);
      if (what === RESTORE) return UNDO.restore(host, kind);
      if (what === RANGE_START) { t = WEAK_MAP_GET(ENDS, data); return t ? t[0] : null; }
      // What is asked only outside a composition lets go of one the page ended, which is still kept here.
      if (what === TARGET || what === APPLY || what === MOVE || ((what === AROUND_TARGET || what === AROUND) && !extra)) composition = null;
      if (what === APPLY || what === COMPOSE || what === AROUND) return record(what, host, kind, data, extra);
      if (what === MOVE) return moved(host, kind, data);
      // A target may put the caret where the edit goes, which is the edit's own move.
      UNDO.hold(1);
      try {
        if (what === AROUND_TARGET) {
          a = around(host, kind, data, extra);
          return a && reached(a, extra) ? staticRange([a.from[0], a.from[1], a.to[0], a.to[1]]) : null;
        }
        t = what === COMPOSE_TARGET ? composingTarget(host, kind) : plan(host, kind);
        return t ? staticRange(t) : null;
      } finally {
        UNDO.hold(-1);
      }
    });
    // What the part that splits and joins blocks uses of this one.
    EDITING.isText = isText; EDITING.isElement = isElement; EDITING.isBlock = isBlock; EDITING.isUnit = isUnit;
    EDITING.isBreak = isBreak; EDITING.index = index; EDITING.childAt = childAt; EDITING.within = within;
    EDITING.style = style; EDITING.length = length; EDITING.drawn = drawn; EDITING.filled = filled; EDITING.holds = holds;
    EDITING.adjacent = adjacent; EDITING.nothing = nothing; EDITING.canonical = canonical; EDITING.squeeze = squeeze;
    EDITING.rebalance = rebalance; EDITING.spaced = spaced; EDITING.holdLine = holdLine; EDITING.prune = prune; EDITING.clearEnd = clearEnd;
    EDITING.held = held; EDITING.textAt = textAt; EDITING.put = put; EDITING.pull = pull; EDITING.write = write;
    EDITING.editableAt = editableAt;
    EDITING.KEPT = KEPT; EDITING.CELLS = CELLS;
    EDITING.PARENT = PARENT; EDITING.FIRST = FIRST; EDITING.LAST = LAST; EDITING.NEXT = NEXT; EDITING.PREVIOUS = PREVIOUS;
    EDITING.DATA = DATA; EDITING.NAME = NAME; EDITING.OWNER = OWNER; EDITING.CREATE_ELEMENT = CREATE_ELEMENT;
    EDITING.CREATE_TEXT = CREATE_TEXT;
    // What the part that formats the selection uses of this one, beside what is above.
    EDITING.follow = follow;
    // What the part that pastes HTML uses of this one.
    EDITING.plan = plan; EDITING.erase = erase; EDITING.apply = apply; EDITING.caretAfter = caretAfter;
  })();
