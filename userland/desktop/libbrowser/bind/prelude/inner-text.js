// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLElement.innerText and outerText: the text as it is rendered (an approximation of the HTML standard's rendered text collection)
  (function () {
    if (typeof g.HTMLElement !== 'function' || 'innerText' in g.HTMLElement.prototype) return;
    var replaceChildren = g.Element.prototype.replaceChildren;
    var ELEMENT_HAS_ATTRIBUTE = UNCURRY(g.Element.prototype.hasAttribute);
    var SHADOW_ROOTS = new SAFE_WEAK_MAP();
    var ATTACH_SHADOW = g.Element && typeof g.Element.prototype.attachShadow === 'function' ? UNCURRY(g.Element.prototype.attachShadow) : null;
    var SHADOW_ROOT_DESC = g.Element ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'shadowRoot') : null;
    var SHADOW_ROOT_GET = SHADOW_ROOT_DESC && SHADOW_ROOT_DESC.get ? UNCURRY(SHADOW_ROOT_DESC.get) : null;
    var SLOT_ASSIGNED = g.HTMLSlotElement && typeof g.HTMLSlotElement.prototype.assignedNodes === 'function' ? UNCURRY(g.HTMLSlotElement.prototype.assignedNodes) : null;
    if (ATTACH_SHADOW) {
      def(g.Element.prototype, 'attachShadow', function attachShadow(init) {
        var sr = ATTACH_SHADOW(this, init);
        WEAK_MAP_SET(SHADOW_ROOTS, this, sr);
        return sr;
      });
    }
    // The members of nodes that the collection reads, as they were before any script of the page: a node of a closed
    // shadow tree is never handed to a function of the page.
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var FIRST_CHILD = getter(g.Node.prototype, 'firstChild'), LAST_CHILD = getter(g.Node.prototype, 'lastChild'),
        NEXT_SIBLING = getter(g.Node.prototype, 'nextSibling'), PREVIOUS_SIBLING = getter(g.Node.prototype, 'previousSibling'),
        IS_CONNECTED = getter(g.Node.prototype, 'isConnected'), TEXT_CONTENT = getter(g.Node.prototype, 'textContent'),
        CHARACTER_DATA = getter(g.CharacterData.prototype, 'data'), TEXT_SLOT = getter(g.Text.prototype, 'assignedSlot'),
        FIRST_ELEMENT = getter(g.Element.prototype, 'firstElementChild'), NEXT_ELEMENT = getter(g.Element.prototype, 'nextElementSibling'),
        SHADOW_HOST = g.ShadowRoot ? getter(g.ShadowRoot.prototype, 'host') : null,
        OWNER = getter(g.Node.prototype, 'ownerDocument');
    // What the setters make and change nodes with, taken the same way, so that neither a node nor the text set is handed over.
    var CREATE_FRAGMENT = UNCURRY(g.Document.prototype.createDocumentFragment), CREATE_TEXT = UNCURRY(g.Document.prototype.createTextNode),
        APPEND_CHILD = UNCURRY(g.Node.prototype.appendChild), REPLACE_CHILD = UNCURRY(g.Node.prototype.replaceChild),
        REMOVE_CHILD = UNCURRY(g.Node.prototype.removeChild), APPEND_DATA = UNCURRY(g.CharacterData.prototype.appendData);
    // The host of a shadow root, or null for what is none.
    var hostOfRoot = function (node) {
      if (!SHADOW_HOST || NODE_KIND(node) !== 11) return null;
      try { return SHADOW_HOST(node); } catch (e) { return null; }
    };
    // The child of a node at a number, or null; and how many it has.
    var childAt = function (node, offset) {
      var child = FIRST_CHILD(node);
      for (; child && offset > 0; offset--) child = NEXT_SIBLING(child);
      return child;
    };
    var childCount = function (node) {
      var child, count = 0;
      for (child = FIRST_CHILD(node); child; child = NEXT_SIBLING(child)) count++;
      return count;
    };
    var bare = function (array) { return OBJECT_SET_PROTOTYPE_OF(array, null); };
    // The text is read without the string functions of the page: a character is taken at an index within the string.
    // The collapsible white space (a space, a tab, a form feed or a carriage return), and with it a line feed.
    var isGap = function (c) { return c === ' ' || c === '\t' || c === '\f' || c === '\r'; };
    var isSpace = function (c) { return c === '\n' || isGap(c); };
    // Whether a string has a character that is not white space.
    var hasInk = function (s) {
      for (var i = 0; i < s.length; i++) if (!isSpace(s[i])) return true;
      return false;
    };
    var feed = function () { return '\n'; };
    // Each run of white space as one space (a single space stays as it is); with lines, the line feeds stay and the spaces
    // next to one go.
    var collapsed = function (s, lines) {
      if (!lines) return substitute(/[\t\n\r\f][ \t\n\r\f]*| [ \t\n\r\f]+/g, s, blank);
      return substitute(/ \n ?|\n /g, substitute(/[\t\f\r][ \t\f\r]*| [ \t\f\r]+/g, s, blank), feed);
    };
    // The first letter of each word in upper case: a letter after no letter, digit or apostrophe.
    var capitalized = function (text) { return substitute(/(?<![\p{L}\p{N}'’])\p{L}/gu, text, STRING_TO_UPPER_CASE); };
    var shadowRootOf = function (element) {
      var sr = WEAK_MAP_GET(SHADOW_ROOTS, element);
      if (sr !== undefined) return sr;
      return SHADOW_ROOT_GET ? SHADOW_ROOT_GET(element) : null;
    };
    var slottedSet = function (sr) {
      var set = new SAFE_SET(), stack = bare([]), cur, i, nodes;
      if (!SLOT_ASSIGNED) return set;
      for (cur = FIRST_CHILD(sr); cur; cur = NEXT_SIBLING(cur)) stack[stack.length] = cur;
      while (stack.length > 0) {
        cur = stack[stack.length - 1];
        stack.length--;
        if (NODE_KIND(cur) !== 1) continue;
        if (ELEMENT_LOCAL_NAME(cur) === 'slot' && ELEMENT_NAMESPACE(cur) === HTML_NS) {
          nodes = SLOT_ASSIGNED(cur, { __proto__: null, flatten: true });
          for (i = 0; i < nodes.length; i++) SET_ADD(set, nodes[i]);
        }
        for (cur = FIRST_CHILD(cur); cur; cur = NEXT_SIBLING(cur)) stack[stack.length] = cur;
      }
      return set;
    };
    var HTML_NS = 'http://www.w3.org/1999/xhtml';
    var SVG_NS = 'http://www.w3.org/2000/svg';
    var svgNonRendered = { __proto__: null, 'script': 1, 'style': 1, 'title': 1, 'desc': 1, 'metadata': 1 };
    var isNonRenderedSvg = function (element) {
      return ELEMENT_NAMESPACE(element) === SVG_NS && svgNonRendered[ELEMENT_LOCAL_NAME(element)] === 1;
    };
    var isClosedDetails = function (element) {
      return ELEMENT_LOCAL_NAME(element) === 'details' && ELEMENT_NAMESPACE(element) === HTML_NS && !ELEMENT_HAS_ATTRIBUTE(element, 'open');
    };
    var firstSummary = function (details) {
      for (var c = FIRST_CHILD(details); c; c = NEXT_SIBLING(c)) {
        if (NODE_KIND(c) === 1 && ELEMENT_LOCAL_NAME(c) === 'summary' && ELEMENT_NAMESPACE(c) === HTML_NS) return c;
      }
      return null;
    };
    var isInertElement = function (element) {
      return ELEMENT_NAMESPACE(element) === HTML_NS && ELEMENT_HAS_ATTRIBUTE(element, 'inert');
    };
    var inClosedDetails = function (element) {
      for (var n = element, p; n; n = p) {
        p = NODE_PARENT(n);
        if (p && NODE_KIND(p) === 1 && isClosedDetails(p) && n !== firstSummary(p)) return true;
        if (!p) p = hostOfRoot(n);
      }
      return false;
    };
    var hasInertAncestor = function (element) {
      for (var n = element; n; n = NODE_PARENT(n) || hostOfRoot(n)) {
        if (NODE_KIND(n) === 1 && isInertElement(n)) return true;
      }
      return false;
    };
    // A fragment of the text with a <br> in place of each line break (an empty part makes no Text).
    var textFragment = function (element, value) {
      var doc = OWNER(element), fragment = CREATE_FRAGMENT(doc), text = SAFE_STRING(value);
      var breaks = /\r\n|\r|\n/g, from = 0, m, part;
      do {
        m = REGEXP_EXEC(breaks, text);
        part = STRING_SLICE(text, from, m ? m.index : text.length);
        if (part !== '') APPEND_CHILD(fragment, CREATE_TEXT(doc, part));
        if (m) { APPEND_CHILD(fragment, NATIVE_CREATE_ELEMENT(doc, 'br')); from = breaks.lastIndex; }
      } while (m);
      return fragment;
    };
    var blockLevel = { 'block': 1, 'flex': 1, 'grid': 1, 'list-item': 1, 'table': 1, 'table-caption': 1, 'flow-root': 1, '-webkit-box': 1 };
    var rowGroup = { 'table-row-group': 1, 'table-header-group': 1, 'table-footer-group': 1 };
    var styleOf = function (element, cache) {
      var s = MAP_GET(cache, element);
      if (s === undefined) { s = GET_COMPUTED_STYLE(element); MAP_SET(cache, element, s); }
      return s;
    };
    // Whether the box of an element is out of its block's flow: it is positioned against a box around it or the window, or
    // it floats (an item of a flex or a grid box does not, whatever its float says).
    var isAside = function (element, cache) {
      var style = styleOf(element, cache), parent, d;
      if (style.position === 'absolute' || style.position === 'fixed') return true;
      if (style.float === 'none') return false;
      parent = NODE_PARENT(element);
      if (!parent || NODE_KIND(parent) !== 1) return true;
      d = styleOf(parent, cache).display;
      return d !== 'flex' && d !== 'inline-flex' && d !== 'grid' && d !== 'inline-grid';
    };
    // What these elements hold is for a browser without them (or is a control's value): none of it has a box.
    var replaced = { __proto__: null, 'progress': 1, 'meter': 1, 'textarea': 1, 'canvas': 1, 'video': 1, 'iframe': 1 };
    // Atomic replaced elements that occupy inline layout inside a cell/block even without text children.
    var atomicContent = { __proto__: null, 'input': 1, 'img': 1, 'textarea': 1, 'canvas': 1, 'video': 1, 'iframe': 1, 'progress': 1, 'meter': 1, 'svg': 1, 'object': 1, 'embed': 1, 'hr': 1, 'button': 1 };
    var childrenHidden = function (element) {
      return NODE_KIND(element) === 1 && replaced[ELEMENT_LOCAL_NAME(element)] === 1 && ELEMENT_NAMESPACE(element) === 'http://www.w3.org/1999/xhtml';
    };
    // Whether content-visibility skips the content of the node now (an element's only), and whether that of an element around
    // an element is.
    var skips = function (node, cache) {
      // A shadow root has children and no style.
      return NODE_KIND(node) === 1 && styleOf(node, cache).contentVisibility !== 'visible' && native.skipsContent(node);
    };
    var inSkipped = function (element, cache) {
      for (var n = NODE_PARENT(element) || hostOfRoot(element); n; n = NODE_PARENT(n) || hostOfRoot(n)) {
        if (skips(n, cache)) return true;
      }
      return false;
    };
    // Whether the element has a box: it and each ancestor (through the shadow host) has a display other than none, and no
    // ancestor hides its children.
    var isRendered = function (element, cache) {
      if (!IS_CONNECTED(element)) return false;
      for (var n = element; n; n = NODE_PARENT(n) || hostOfRoot(n)) {
        if (NODE_KIND(n) !== 1) continue;
        if (styleOf(n, cache).display === 'none' || isNonRenderedSvg(n)) return false;
        if (n !== element && childrenHidden(n)) return false;
      }
      return true;
    };
    var cellUnselectable = function (element, cache, limits) {
      return !!limits && styleOf(element, cache).userSelect === 'none' && !isEditable(element);
    };
    var sibling = function (element, wanted, cache, limits) {
      for (var s = NEXT_ELEMENT(element); s; s = NEXT_ELEMENT(s)) {
        var d = styleOf(s, cache).display;
        if (wanted[d] === 1) {
          if (wanted === cellOnly && cellUnselectable(s, cache, limits)) continue;
          return true;
        }
        if (wanted === rowOnly && rowGroup[d] === 1) {
          for (var r = FIRST_ELEMENT(s); r; r = NEXT_ELEMENT(r)) if (styleOf(r, cache).display === 'table-row') return true;
        }
      }
      return false;
    };
    var cellOnly = { 'table-cell': 1 }, rowOnly = { 'table-row': 1 };
    // Whether a row follows the element in its table.
    var rowFollows = function (element, cache) {
      for (var n = element; n && NODE_KIND(n) === 1; n = NODE_PARENT(n)) {
        var d = styleOf(n, cache).display;
        if (d === 'table' || d === 'inline-table') return false;
        if (sibling(n, rowOnly, cache)) return true;
      }
      return false;
    };
    // The italic letters text-transform: math-auto writes a text of one character with (MathML Core's italic mappings):
    // each run's first and last letters and the italic of its first.  Every one is below U+10000, so a text of one unit.
    var CHAR_CODE_AT = UNCURRY(String.prototype.charCodeAt), FROM_CODE_POINT = String.fromCodePoint;
    var ITALICS = [0x41, 0x5a, 0x1d434, 0x68, 0x68, 0x210e, 0x61, 0x7a, 0x1d44e, 0x131, 0x131, 0x1d6a4, 0x237, 0x237, 0x1d6a5,
      0x391, 0x3a1, 0x1d6e2, 0x3a3, 0x3a9, 0x1d6f4, 0x3b1, 0x3c9, 0x1d6fc, 0x3d1, 0x3d1, 0x1d717, 0x3d5, 0x3d5, 0x1d719,
      0x3d6, 0x3d6, 0x1d71b, 0x3f0, 0x3f0, 0x1d718, 0x3f1, 0x3f1, 0x1d71a, 0x3f4, 0x3f4, 0x1d6f3, 0x3f5, 0x3f5, 0x1d716,
      0x2202, 0x2202, 0x1d715, 0x2207, 0x2207, 0x1d6fb];
    var italic = function (letter) {
      var code = CHAR_CODE_AT(letter, 0);
      for (var i = 0; i < ITALICS.length; i += 3) {
        if (code >= ITALICS[i] && code <= ITALICS[i + 1]) return FROM_CODE_POINT(ITALICS[i + 2] + code - ITALICS[i]);
      }
      return letter;
    };
    // The text of a node's data (or of the part of it taken) as text-transform shows it.
    var transformed = function (text, transform, data) {
      if (transform === 'math-auto') return data.length === 1 && text.length === 1 ? italic(text) : text;
      if (transform === 'uppercase') return STRING_TO_UPPER_CASE(text);
      if (transform === 'lowercase') return STRING_TO_LOWER_CASE(text);
      if (transform === 'capitalize') return capitalized(text);
      return text;
    };
    // The first node a range covers from its boundary on within root: the Text or the child at the offset, else what follows the container inside root (or null).
    var nodeAtWithin = function (node, offset, root) {
      if (NODE_KIND(node) !== 1 && NODE_KIND(node) !== 9 && NODE_KIND(node) !== 11) return node;
      var child = childAt(node, offset);
      if (child) return child;
      for (; node && node !== root; node = NODE_PARENT(node)) if (NEXT_SIBLING(node)) return NEXT_SIBLING(node);
      return null;
    };
    var hasNonEmptyText = function (node) {
      var stack = bare([]), cur, c;
      for (c = FIRST_CHILD(node); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
      while (stack.length > 0) {
        cur = stack[stack.length - 1];
        stack.length--;
        if (NODE_KIND(cur) === 3 || NODE_KIND(cur) === 4) {
          if (hasInk(CHARACTER_DATA(cur))) return true;
        } else if (NODE_KIND(cur) === 1) {
          for (c = FIRST_CHILD(cur); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
        }
      }
      return false;
    };
    var hasUnselectableOnly = function (node, cache) {
      var stack = bare([]), cur, c, sawUnselectable = false;
      for (c = FIRST_CHILD(node); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
      while (stack.length > 0) {
        cur = stack[stack.length - 1];
        stack.length--;
        if (NODE_KIND(cur) === 1) {
          if (isInertElement(cur) || (styleOf(cur, cache).userSelect === 'none' && !isEditable(cur))) { sawUnselectable = true; continue; }
          if (styleOf(cur, cache).display === 'none') continue;
          for (c = FIRST_CHILD(cur); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
        } else if (NODE_KIND(cur) === 3 || NODE_KIND(cur) === 4) {
          if (hasInk(CHARACTER_DATA(cur))) return false;
        }
      }
      return sawUnselectable;
    };
    // Finishes one element after its children have been collected.
    var finishElement = function (node, d, name, closeCount, items, cache, limits, f, parentFrame) {
      if (limits && SET_HAS(limits.endAncestors, node)) {
        if (d === 'table-cell' && NEXT_SIBLING(node) === limits.stop && NODE_KIND(limits.endNode) === 1 && !FIRST_CHILD(limits.endNode) && sibling(node, cellOnly, cache, limits)) {
          items[items.length] = { __proto__: null, text: '\t', collapsible: false, cellTab: true };
        }
        return;
      }
      if (limits && f.openBoundaryIdx >= 0 && !f.hasContent && name !== 'hr' && items[f.openBoundaryIdx] && items[f.openBoundaryIdx].openBoundary) {
        items[f.openBoundaryIdx] = { __proto__: null, crossedBlock: true };
      }
      if (d === 'table-cell') {
        if (limits) {
          var cellActive = f.hasContent || (SET_HAS(limits.startAncestors, node) && (limits.startHadRendered || (!hasInertAncestor(node) && !hasUnselectableOnly(node, cache))));
          if (cellActive && f.rowFrame) f.rowFrame.rowActive = true;
          if (f.endedWithBr) {
            items[items.length] = { __proto__: null, boundary: 1, keepAtEnd: true };
            if (parentFrame && parentFrame.closedChildBoundary < 1) parentFrame.closedChildBoundary = 1;
          } else if (f.closedChildBoundary === 0 && sibling(node, cellOnly, cache, limits) && (cellActive || (limits.inTableRoot && !limits.hasAnyContent) || (f.rowFrame && (f.rowFrame.rowActive || f.rowFrame.rowStarted)))) {
            items[items.length] = { __proto__: null, text: '\t', collapsible: false, cellTab: true };
            if (parentFrame) parentFrame.closedChildBoundary = 0;
          }
        } else if (sibling(node, cellOnly, cache, limits)) {
          items[items.length] = { __proto__: null, text: '\t', collapsible: false, cellTab: true };
        }
      }
      if (d === 'table-row') {
        if (limits) {
          if (f.rowActive && rowFollows(node, cache)) {
            var rb = 1 - f.closedChildBoundary;
            if (rb > 0) {
              items[items.length] = { __proto__: null, boundary: rb };
              limits.hasAnyContent = true;
            }
            if (parentFrame && parentFrame.closedChildBoundary < 1) parentFrame.closedChildBoundary = 1;
          }
        } else if (rowFollows(node, cache)) {
          items[items.length] = { __proto__: null, text: '\n', collapsible: false };
        }
      }
      // What is out of the flow and shows nothing leaves nothing.
      if (f.aside && !f.hasContent) items.length = f.aside.index;
      else if (f.aside) items[items.length] = { __proto__: null, aside: -1, from: f.aside };
      if (closeCount) {
        if (limits) {
          var startedIn = SET_HAS(limits.startAncestors, node);
          var brOnly = f.hasContent && !f.hasNonBr;
          var want = f.hasContent ? ((startedIn || !limits.hasNonBrAny) && brOnly ? 1 : closeCount) : ((startedIn && limits.nextIsBlock && limits.startHadRendered && !limits.exitedBoundary) ? 1 : ((!startedIn && name === 'p' && limits.hasNonBrAny && hasNonEmptyText(node)) ? 1 : 0));
          if (want > 0) {
            var emit = want - f.closedChildBoundary;
            if (emit > 0) {
              if (emit > 1 && items.length > 0 && items[items.length - 1] && items[items.length - 1].fromExited && !f.hasNonBr) {
                if (items[items.length - 1].boundary < emit) items[items.length - 1].boundary = emit;
                items[items.length - 1].fromExited = false;
              } else {
                items[items.length] = { __proto__: null, boundary: emit, fromExited: !f.hasContent && startedIn };
              }
            }
            var merged = want > f.closedChildBoundary ? want : f.closedChildBoundary;
            if (parentFrame && parentFrame.closedChildBoundary < merged) parentFrame.closedChildBoundary = merged;
          } else {
            items[items.length] = { __proto__: null, crossedBlock: true };
          }
        } else {
          items[items.length] = closeCount;
        }
      }
    };
    // Whether rendered content (non-whitespace text, <br>, or atomic replaced element) follows node within the enclosing block.
    var hasRenderedSiblingAfter = function (node, cache, forSelection) {
      var cur = node, p, st, d;
      for (;;) {
        if (NEXT_SIBLING(cur)) { cur = NEXT_SIBLING(cur); break; }
        p = NODE_PARENT(cur);
        if (!p || NODE_KIND(p) !== 1 || isBlockBoundary(p, cache)) return false;
        cur = p;
      }
      while (cur) {
        if (NODE_KIND(cur) === 3 || NODE_KIND(cur) === 4) {
          if (!forSelection || !NODE_PARENT(cur) || NODE_KIND(NODE_PARENT(cur)) !== 1 || styleOf(TEXT_SLOT(cur) || NODE_PARENT(cur), cache).userSelect !== 'none' || isEditable(NODE_PARENT(cur))) {
            if (textAfterState(cur, 0, cache) > 0) return true;
          }
        } else if (NODE_KIND(cur) === 1) {
          st = styleOf(cur, cache);
          d = st.display;
          if (d !== 'none' && (!forSelection || (!isInertElement(cur) && ELEMENT_LOCAL_NAME(cur) !== 'select'))) {
            if (isBlockBoundary(cur, cache)) return cur === NEXT_SIBLING(node);
            if (ELEMENT_LOCAL_NAME(cur) === 'br' && ELEMENT_NAMESPACE(cur) === HTML_NS) return true;
            if (atomicContent[ELEMENT_LOCAL_NAME(cur)] === 1 && ELEMENT_NAMESPACE(cur) === HTML_NS && st.visibility === 'visible') return true;
            if (!childrenHidden(cur) && FIRST_CHILD(cur)) { cur = FIRST_CHILD(cur); continue; }
          }
        }
        for (;;) {
          if (NEXT_SIBLING(cur)) { cur = NEXT_SIBLING(cur); break; }
          p = NODE_PARENT(cur);
          if (!p || NODE_KIND(p) !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      return false;
    };
    // Marks the current frame in O(1); propagated upward once when each frame pops.
    var markContent = function (f, isBr, limits, isAtomic) {
      f.hasContent = true;
      if (limits) limits.hasAnyContent = true;
      if (!isBr && !isAtomic) {
        f.hasNonBr = true;
        if (limits) limits.hasNonBrAny = true;
      }
      f.closedChildBoundary = 0;
      if (f.d === 'table-cell') f.endedWithBr = !!isBr;
      if (f.rowFrame) f.rowFrame.rowActive = true;
    };
    // Propagates child frame content flags to its parent on pop (O(1) per element).
    var propagateContent = function (child, parent) {
      if (!parent) return;
      if (child.hasContent) {
        parent.hasContent = true;
        if (child.closedChildBoundary === 0) parent.closedChildBoundary = 0;
      }
      if (child.closedChildBoundary > parent.closedChildBoundary) parent.closedChildBoundary = child.closedChildBoundary;
      if (child.hasNonBr) parent.hasNonBr = true;
      if (parent.d === 'table-cell' && child.hasContent && !child.endedWithBr) parent.endedWithBr = false;
    };
    // Computes the initial child traversal state for an element (handling closed <details> and shadow DOM slotting).
    var childFrame = function (node, d, name, closeCount, isRoot, limits, rowFrame) {
      var rf = d === 'table-row' ? null : rowFrame, sr = NODE_KIND(node) === 1 ? shadowRootOf(node) : null, sum, start, next, slotted, c, frame;
      if (NODE_KIND(node) === 1 && isClosedDetails(node)) {
        sum = firstSummary(node);
        start = limits && MAP_GET(limits.path, node);
        next = (sum && (!start || start === sum)) ? sum : null;
        frame = { __proto__: null, node: node, nextChild: next, onlyChild: true, slotted: null, d: d, name: name, closeCount: closeCount, isRoot: isRoot, hasContent: false, hasNonBr: false, rowActive: false, rowFrame: rf, closedChildBoundary: 0, endedWithBr: false, openBoundaryIdx: -1, aside: null };
      } else {
        slotted = sr ? slottedSet(sr) : null;
        c = (limits && MAP_GET(limits.path, node)) || FIRST_CHILD(node);
        frame = { __proto__: null, node: node, nextChild: c, onlyChild: false, slotted: slotted, d: d, name: name, closeCount: closeCount, isRoot: isRoot, hasContent: false, hasNonBr: false, rowActive: false, rowFrame: rf, closedChildBoundary: 0, endedWithBr: false, openBoundaryIdx: -1, aside: null };
      }
      if (d === 'table-row') {
        frame.rowFrame = frame;
        if (limits && node === limits.startNode && !hasInertAncestor(node)) frame.rowStarted = true;
      }
      return frame;
    };
    // Iteratively collects the items of root's children using an explicit stack (safe at depth 20000+).
    var collectChildren = function (root, items, cache, limits) {
      var rootD = NODE_KIND(root) === 1 ? styleOf(root, cache).display : '';
      if (limits) limits.inTableRoot = rootD === 'table' || rowGroup[rootD] === 1 || rootD === 'table-row';
      var rootF = childFrame(root, rootD, '', 0, true, limits, null);
      var stack = bare([rootF]);
      if (limits && limits.exitedStart.length > 0) {
        var exitedBlockDone = false;
        for (var ei = 0; ei < limits.exitedStart.length; ei++) {
          var ex = limits.exitedStart[ei];
          if (SET_HAS(limits.endAncestors, ex)) continue;
          var exStyle = styleOf(ex, cache), exD = exStyle.display, exName = ELEMENT_LOCAL_NAME(ex);
          if (exD === 'none') continue;
          if (exD === 'table-cell') {
            var exCellActive = limits.startHadRendered || (!FIRST_CHILD(ex) && !hasInertAncestor(ex));
            if (exCellActive) {
              var exLast = LAST_CHILD(ex);
              if (exLast && NODE_KIND(exLast) === 1 && ELEMENT_LOCAL_NAME(exLast) === 'br' && ELEMENT_NAMESPACE(exLast) === HTML_NS) {
                var exRow = NODE_PARENT(ex);
                if (sibling(ex, cellOnly, cache, limits) || (exRow !== limits.endNode && !SET_HAS(limits.endAncestors, exRow))) {
                  items[items.length] = { __proto__: null, boundary: 1, keepAtEnd: true };
                  limits.hasAnyContent = true;
                }
              } else if (sibling(ex, cellOnly, cache, limits)) {
                items[items.length] = { __proto__: null, text: '\t', collapsible: false, cellTab: true };
                limits.hasAnyContent = true;
              }
              limits.exitedRowActive = NODE_PARENT(ex);
              if (limits.exitedRowActive === root) rootF.rowActive = true;
            }
          } else if (exD === 'table-row') {
            if (!exitedBlockDone && rowFollows(ex, cache) && (limits.startHadRendered || limits.exitedRowActive === ex)) {
              items[items.length] = { __proto__: null, boundary: 1 };
              exitedBlockDone = true;
              limits.hasAnyContent = true;
            }
          } else if ((exName === 'p' || blockLevel[exD] === 1) && !isAside(ex, cache)) {
            var lastChild = LAST_CHILD(ex);
            var endsWithBlock = exD !== 'table' && lastChild && NODE_KIND(lastChild) === 1 && blockLevel[styleOf(lastChild, cache).display] === 1;
            if (!exitedBlockDone && !endsWithBlock && limits.first !== null && limits.nextIsBlock && (limits.startHadRendered || (exD === 'table' && limits.exitedRowActive !== null))) {
              items[items.length] = { __proto__: null, boundary: 1, fromExited: true };
              exitedBlockDone = true;
              limits.exitedBoundary = true;
              limits.hasAnyContent = true;
            } else {
              items[items.length] = { __proto__: null, crossedBlock: true };
            }
          }
        }
      }
      if (limits && limits.first === null) return;
      while (stack.length > 0 && !(limits && limits.done)) {
        var f = stack[stack.length - 1];
        var node = f.nextChild;
        if (!node) {
          stack.length--;
          if (!f.isRoot) {
            var pf = stack[stack.length - 1];
            if (limits && limits.exitedRowActive === f.node) f.rowActive = true;
            propagateContent(f, pf);
            if (limits && SET_HAS(limits.endAncestors, f.node)) {
              limits.done = true;
              break;
            }
            finishElement(f.node, f.d, f.name, f.closeCount, items, cache, limits, f, pf);
          }
          continue;
        }
        f.nextChild = f.onlyChild ? null : NEXT_SIBLING(node);
        if (f.slotted && !SET_HAS(f.slotted, node)) {
          if (limits && (node === limits.stop || SET_HAS(limits.endAncestors, node))) { limits.done = true; break; }
          continue;
        }
        if (limits && node === limits.stop) {
          limits.done = true;
          if (node !== limits.endNode) {
            if (NODE_KIND(node) === 1 && NODE_PARENT(node) === limits.endNode && !SET_HAS(limits.startAncestors, node)) {
              var stopD = styleOf(node, cache).display;
              if (blockLevel[stopD] === 1 && stopD !== 'table') items[items.length] = { __proto__: null, openBoundary: 1 };
            }
            break;
          }
        }
        var t = NODE_KIND(node), style, d, name, openCount, closeCount, from, to;
        if (t === 3 || t === 4) {
          var parent = NODE_PARENT(node);
          if (!parent || NODE_KIND(parent) !== 1) { parent = parent && hostOfRoot(parent); if (!parent) continue; }
          style = styleOf(parent, cache);
          if (style.visibility !== 'visible') continue;
          if (limits && styleOf(TEXT_SLOT(node) || parent, cache).userSelect === 'none' && !isEditable(parent)) {
            if (hasInk(CHARACTER_DATA(node))) items[items.length] = { __proto__: null, visualOnly: true };
            continue;
          }
          from = 0;
          to = CHARACTER_DATA(node).length;
          if (limits && node === limits.startNode) from = limits.startOffset;
          if (limits && node === limits.endNode) to = limits.endOffset;
          var data = transformed(STRING_SLICE(CHARACTER_DATA(node), from, to), style.textTransform, CHARACTER_DATA(node)), ws = style.whiteSpace;
          var chunk;
          if (ws === 'pre' || ws === 'pre-wrap' || ws === 'break-spaces') chunk = { __proto__: null, text: data, collapsible: false };
          else if (ws === 'pre-line') chunk = { __proto__: null, text: collapsed(data, true), collapsible: true };
          else chunk = { __proto__: null, text: collapsed(data, false), collapsible: true };
          if (!limits || chunk.text !== '') items[items.length] = chunk;
          if (limits && chunk.text !== '' && (chunk.text !== ' ' || !chunk.collapsible)) markContent(f, false, limits);
          continue;
        }
        if (t !== 1) continue;
        style = styleOf(node, cache);
        d = style.display;
        name = ELEMENT_LOCAL_NAME(node);
        if (d === 'none' || isNonRenderedSvg(node) || (limits && name === 'select')) {
          if (limits && SET_HAS(limits.endAncestors, node)) { limits.done = true; break; }
          continue;
        }
        if (limits && isInertElement(node)) {
          if (blockLevel[d] === 1 && !SET_HAS(limits.startAncestors, node) && !(items.length > 0 && items[items.length - 1] && items[items.length - 1].boundary)) {
            items[items.length] = { __proto__: null, openBoundary: 1 };
          }
          if (SET_HAS(limits.endAncestors, node)) { limits.done = true; break; }
          continue;
        }
        openCount = (name === 'p' && !limits) ? 2 : (blockLevel[d] === 1 ? 1 : 0);
        closeCount = name === 'p' ? 2 : (blockLevel[d] === 1 ? 1 : 0);
        var openIdx = -1, aside = null;
        // In a selection, a box out of the flow breaks no line: its text goes on right after what is before it.
        if (limits && closeCount && isAside(node, cache)) {
          openCount = 0;
          closeCount = 0;
          aside = { __proto__: null, aside: 1, index: items.length, spaced: false, follows: hasRenderedSiblingAfter(node, cache, false) };
          items[items.length] = aside;
        }
        if (openCount) {
          if (limits) {
            if (!SET_HAS(limits.startAncestors, node) && !(items.length > 0 && items[items.length - 1] && items[items.length - 1].boundary)) {
              openIdx = items.length;
              items[items.length] = { __proto__: null, openBoundary: openCount };
            }
          } else {
            items[items.length] = openCount;
          }
        }
        if (d === 'table-cell' && cellUnselectable(node, cache, limits)) {
          if (SET_HAS(limits.endAncestors, node)) { limits.done = true; break; }
          continue;
        }
        if (name === 'br' && ELEMENT_NAMESPACE(node) === HTML_NS && !(limits && style.userSelect === 'none' && !isEditable(node))) {
          if (limits) {
            var trailingBr = !hasRenderedSiblingAfter(node, cache, true);
            if (!trailingBr) {
              items[items.length] = { __proto__: null, text: '\n', collapsible: false, br: true };
              markContent(f, false, limits, false);
            } else if (!hasRenderedBefore(node, 0, cache, false) || (SET_HAS(limits.startAncestors, f.node) && !SET_HAS(limits.endAncestors, f.node) && !f.hasNonBr)) {
              items[items.length] = { __proto__: null, text: '', placeholder: true, brPlaceholder: !f.isRoot || hasRenderedSiblingAfter(node, cache, false) };
              markContent(f, true, limits, false);
            } else if (f.d === 'table-cell') {
              f.endedWithBr = true;
            }
          } else {
            items[items.length] = { __proto__: null, text: '\n', collapsible: false, br: true };
          }
        }
        var childF = childFrame(node, d, name, closeCount, false, limits, f.rowFrame);
        childF.openBoundaryIdx = openIdx;
        childF.aside = aside;
        if (atomicContent[name] === 1 && ELEMENT_NAMESPACE(node) === HTML_NS && style.visibility === 'visible') {
          if (limits) {
            if (name !== 'hr' && !(childrenHidden(node) && (SET_HAS(limits.startAncestors, node) || SET_HAS(limits.endAncestors, node)))) {
              items[items.length] = { __proto__: null, text: '', placeholder: true };
              markContent(childF, false, limits, true);
            }
          } else if (name !== 'hr' && name !== 'button') {
            items[items.length] = { __proto__: null, text: '', atomic: true };
          }
        }
        if (limits && limits.exitedRowActive === node) childF.rowActive = true;
        if (!childrenHidden(node) && FIRST_CHILD(node) && !skips(node, cache)) {
          stack[stack.length] = childF;
        } else {
          if (limits && SET_HAS(limits.endAncestors, node)) { limits.done = true; break; }
          propagateContent(childF, f);
          finishElement(node, d, name, closeCount, items, cache, limits, childF, f);
        }
      }
      if (limits && limits.done) {
        while (stack.length > 1) {
          var uf = stack[stack.length - 1];
          stack.length--;
          var upf = stack[stack.length - 1];
          if (limits.exitedRowActive === uf.node) uf.rowActive = true;
          propagateContent(uf, upf);
          finishElement(uf.node, uf.d, uf.name, uf.closeCount, items, cache, limits, uf, upf);
        }
      }
    };
    // Whether an element forms a line/block boundary for rendered whitespace collapsing.
    var isBlockBoundary = function (element, cache) {
      var d = styleOf(element, cache).display;
      return ELEMENT_LOCAL_NAME(element) === 'p' || blockLevel[d] === 1 || d === 'table-row' || d === 'table-cell' || rowGroup[d] === 1;
    };
    // Classifies the trailing character of a text slice for leading-space collapsing:
    // 1 = non-space rendered char (keep following space), -1 = line break or collapsible space (drop following space), 0 = empty/invisible.
    var textBeforeState = function (node, endOffset, cache) {
      var parent = NODE_PARENT(node), style, ws, slice, ch;
      if (endOffset <= 0) return 0;
      if (!parent || NODE_KIND(parent) !== 1) { parent = parent && hostOfRoot(parent); if (!parent) return 0; }
      style = styleOf(parent, cache);
      if (style.visibility !== 'visible') return 0;
      slice = STRING_SLICE(CHARACTER_DATA(node), 0, endOffset);
      if (slice.length === 0) return 0;
      ch = slice[slice.length - 1];
      ws = style.whiteSpace;
      if (ws === 'pre' || ws === 'pre-wrap' || ws === 'break-spaces') return ch === '\n' ? -1 : 1;
      return isSpace(ch) ? -1 : 1;
    };
    // Classifies a text slice after a selection end for trailing-space collapsing:
    // 1 = non-space rendered char follows on the same line (keep trailing space), -1 = line break follows (drop), 0 = only collapsible spaces/invisible.
    var textAfterState = function (node, startOffset, cache) {
      var parent = NODE_PARENT(node), style, ws, slice, i, ch;
      if (startOffset >= CHARACTER_DATA(node).length) return 0;
      if (!parent || NODE_KIND(parent) !== 1) { parent = parent && hostOfRoot(parent); if (!parent) return 0; }
      style = styleOf(parent, cache);
      if (style.visibility !== 'visible') return 0;
      slice = STRING_SLICE(CHARACTER_DATA(node), startOffset);
      if (slice.length === 0) return 0;
      ws = style.whiteSpace;
      if (ws === 'pre' || ws === 'pre-wrap' || ws === 'break-spaces') return slice[0] === '\n' ? -1 : 1;
      if (ws === 'pre-line') {
        for (i = 0; i < slice.length; i++) {
          ch = slice[i];
          if (ch === '\n') return -1;
          if (!isGap(ch)) return 1;
        }
        return 0;
      }
      return hasInk(slice) ? 1 : 0;
    };
    // Whether rendered non-space content immediately precedes (sn, so) on the same line (so a leading space in the selection is rendered).
    var hasRenderedBefore = function (sn, so, cache, forSelection) {
      var cur, st, d, p, skipTop = null;
      if (inClosedDetails(sn)) return false;
      for (p = NODE_KIND(sn) === 1 ? sn : NODE_PARENT(sn); p; p = NODE_PARENT(p)) {
        if (NODE_KIND(p) !== 1) continue;
        if (childrenHidden(p) && p !== sn) return false;
        if (styleOf(p, cache).display === 'none') {
          if (!forSelection || isBlockBoundary(p, cache)) return false;
          skipTop = p;
        }
        if (forSelection && ELEMENT_LOCAL_NAME(p) === 'select' && ELEMENT_NAMESPACE(p) === HTML_NS) return false;
        if (forSelection && isInertElement(p)) {
          if (isBlockBoundary(p, cache)) return false;
          skipTop = p;
        }
      }
      if (skipTop) {
        cur = skipTop;
        sn = skipTop;
      } else if (NODE_KIND(sn) === 3 || NODE_KIND(sn) === 4) {
        p = NODE_PARENT(sn);
        if (!forSelection || !p || NODE_KIND(p) !== 1 || styleOf(TEXT_SLOT(sn) || p, cache).userSelect !== 'none' || isEditable(p)) {
          if (forSelection) {
            if (so > 0 && p && NODE_KIND(p) === 1 && styleOf(p, cache).visibility === 'visible' && hasInk(STRING_SLICE(CHARACTER_DATA(sn), 0, so))) return true;
          } else {
            st = textBeforeState(sn, so, cache);
            if (st !== 0) return st > 0;
          }
        }
        cur = sn;
      } else if (NODE_KIND(sn) === 1 || NODE_KIND(sn) === 9 || NODE_KIND(sn) === 11) {
        if (so > 0) {
          cur = childAt(sn, so - 1);
        } else {
          if (forSelection && NODE_KIND(sn) === 1 && !FIRST_CHILD(sn) && styleOf(sn, cache).display === 'list-item') return true;
          if (NODE_KIND(sn) === 1 && isBlockBoundary(sn, cache)) return false;
          cur = sn;
        }
      } else {
        return false;
      }
      // Step backward in tree order within the enclosing block.
      if (cur === sn) {
        for (;;) {
          if (PREVIOUS_SIBLING(cur)) { cur = PREVIOUS_SIBLING(cur); break; }
          p = NODE_PARENT(cur);
          if (!p || NODE_KIND(p) !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      while (cur) {
        if (NODE_KIND(cur) === 3 || NODE_KIND(cur) === 4) {
          if (!forSelection || !NODE_PARENT(cur) || NODE_KIND(NODE_PARENT(cur)) !== 1 || styleOf(TEXT_SLOT(cur) || NODE_PARENT(cur), cache).userSelect !== 'none' || isEditable(NODE_PARENT(cur))) {
            if (forSelection) {
              if (NODE_PARENT(cur) && NODE_KIND(NODE_PARENT(cur)) === 1 && styleOf(NODE_PARENT(cur), cache).visibility === 'visible' && hasInk(CHARACTER_DATA(cur))) return true;
            } else {
              st = textBeforeState(cur, CHARACTER_DATA(cur).length, cache);
              if (st !== 0) return st > 0;
            }
          }
        } else if (NODE_KIND(cur) === 1) {
          d = styleOf(cur, cache).display;
          if (d !== 'none' && (!forSelection || (!isInertElement(cur) && ELEMENT_LOCAL_NAME(cur) !== 'select'))) {
            if (isBlockBoundary(cur, cache)) return false;
            if (ELEMENT_LOCAL_NAME(cur) === 'br' && ELEMENT_NAMESPACE(cur) === 'http://www.w3.org/1999/xhtml') {
              return !!forSelection;
            } else if (forSelection && atomicContent[ELEMENT_LOCAL_NAME(cur)] === 1 && ELEMENT_NAMESPACE(cur) === HTML_NS && styleOf(cur, cache).visibility === 'visible') {
              return true;
            } else if (!childrenHidden(cur) && LAST_CHILD(cur)) { cur = LAST_CHILD(cur); continue; }
          }
        }
        for (;;) {
          if (PREVIOUS_SIBLING(cur)) { cur = PREVIOUS_SIBLING(cur); break; }
          p = NODE_PARENT(cur);
          if (!p || NODE_KIND(p) !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      return false;
    };
    // Whether rendered non-space content follows (en, eo) on the same line (so a trailing space in the selection is rendered).
    var hasRenderedAfter = function (en, eo, cache) {
      var cur, st, d, p;
      for (p = NODE_KIND(en) === 1 ? en : NODE_PARENT(en); p; p = NODE_PARENT(p)) {
        if (NODE_KIND(p) !== 1) continue;
        if (styleOf(p, cache).display === 'none') return false;
        if (p !== en && childrenHidden(p)) return false;
      }
      if (NODE_KIND(en) === 3 || NODE_KIND(en) === 4) {
        st = textAfterState(en, eo, cache);
        if (st !== 0) return st > 0;
        cur = en;
      } else if (NODE_KIND(en) === 1 || NODE_KIND(en) === 9 || NODE_KIND(en) === 11) {
        cur = childAt(en, eo);
        if (!cur) {
          if (NODE_KIND(en) === 1 && isBlockBoundary(en, cache)) return false;
          cur = en;
        }
      } else {
        return false;
      }
      // Step forward in tree order within the enclosing block.
      if (cur === en) {
        for (;;) {
          if (NEXT_SIBLING(cur)) { cur = NEXT_SIBLING(cur); break; }
          p = NODE_PARENT(cur);
          if (!p || NODE_KIND(p) !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      while (cur) {
        if (NODE_KIND(cur) === 3 || NODE_KIND(cur) === 4) {
          st = textAfterState(cur, 0, cache);
          if (st !== 0) return st > 0;
        } else if (NODE_KIND(cur) === 1) {
          d = styleOf(cur, cache).display;
          if (d !== 'none') {
            if (isBlockBoundary(cur, cache)) return false;
            if (ELEMENT_LOCAL_NAME(cur) === 'br' && ELEMENT_NAMESPACE(cur) === 'http://www.w3.org/1999/xhtml') return false;
            if (!childrenHidden(cur) && FIRST_CHILD(cur)) { cur = FIRST_CHILD(cur); continue; }
          }
        }
        for (;;) {
          if (NEXT_SIBLING(cur)) { cur = NEXT_SIBLING(cur); break; }
          p = NODE_PARENT(cur);
          if (!p || NODE_KIND(p) !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      return false;
    };
    // Whether selectable rendered content exists at or after (en, eo) inside root (so a preceding block boundary flushes before en).
    var hasSelectableAtEnd = function (en, eo, cache, root) {
      var p, st, stack, cur, c, d, sum, anc;
      if (inClosedDetails(en) || hasInertAncestor(en)) return false;
      for (p = NODE_KIND(en) === 1 ? en : NODE_PARENT(en); p; p = NODE_PARENT(p)) {
        if (NODE_KIND(p) !== 1) continue;
        if (styleOf(p, cache).display === 'none') return false;
        if (p !== en && childrenHidden(p)) return false;
        if (ELEMENT_LOCAL_NAME(p) === 'select' && ELEMENT_NAMESPACE(p) === HTML_NS) return false;
      }
      stack = bare([]);
      if (NODE_KIND(en) === 3 || NODE_KIND(en) === 4) {
        p = NODE_PARENT(en);
        if (p && NODE_KIND(p) === 1) {
          st = styleOf(p, cache);
          if (st.visibility === 'visible' && (styleOf(TEXT_SLOT(en) || p, cache).userSelect !== 'none' || isEditable(p)) && eo < CHARACTER_DATA(en).length && textAfterState(en, eo, cache) !== 0) return true;
        }
        for (anc = en; anc && anc !== root; anc = NODE_PARENT(anc)) {
          for (c = NEXT_SIBLING(anc); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
        }
      } else if (NODE_KIND(en) === 1) {
        if (!childrenHidden(en)) {
          if (isClosedDetails(en)) {
            sum = firstSummary(en);
            for (c = childAt(en, eo); c; c = NEXT_SIBLING(c)) if (c === sum) stack[stack.length] = c;
          } else {
            for (c = childAt(en, eo); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
          }
        }
        for (anc = en; anc && anc !== root; anc = NODE_PARENT(anc)) {
          for (c = NEXT_SIBLING(anc); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
        }
      } else {
        return false;
      }
      while (stack.length > 0) {
        cur = stack[stack.length - 1];
        stack.length--;
        if (NODE_KIND(cur) === 3 || NODE_KIND(cur) === 4) {
          p = NODE_PARENT(cur);
          if (!p || NODE_KIND(p) !== 1) continue;
          st = styleOf(p, cache);
          if (st.visibility !== 'visible') continue;
          if (styleOf(TEXT_SLOT(cur) || p, cache).userSelect === 'none' && !isEditable(p)) continue;
          if (textAfterState(cur, 0, cache) > 0) return true;
        } else if (NODE_KIND(cur) === 1) {
          st = styleOf(cur, cache);
          d = st.display;
          if (d === 'none' || isInertElement(cur) || ELEMENT_LOCAL_NAME(cur) === 'select') continue;
          if (d === 'table-cell' && st.userSelect === 'none' && !isEditable(cur)) continue;
          if (ELEMENT_LOCAL_NAME(cur) === 'br' && ELEMENT_NAMESPACE(cur) === HTML_NS && !(st.userSelect === 'none' && !isEditable(cur))) return true;
          if (atomicContent[ELEMENT_LOCAL_NAME(cur)] === 1 && ELEMENT_NAMESPACE(cur) === HTML_NS && st.visibility === 'visible') return true;
          if (childrenHidden(cur)) continue;
          if (isClosedDetails(cur)) {
            sum = firstSummary(cur);
            if (sum) stack[stack.length] = sum;
          } else {
            for (c = FIRST_CHILD(cur); c; c = NEXT_SIBLING(c)) stack[stack.length] = c;
          }
        }
      }
      return false;
    };
    // Whether nothing of a block is shown after the end (en, eo) of a selection: the line break that a kept text ends with
    // there ends its last line and starts no other.
    var endsBlock = function (en, eo, cache) {
      var last = en, text = NODE_KIND(en) === 3 || NODE_KIND(en) === 4;
      if (text && eo < CHARACTER_DATA(en).length) return false;
      if (!text && eo > 0) last = childAt(en, eo - 1);
      while (last && NODE_KIND(last) === 1 && LAST_CHILD(last)) last = LAST_CHILD(last);
      return !!last && !hasRenderedSiblingAfter(last, cache, false);
    };
    // The rendered text of the element: the items joined, the breaks at the ends dropped and the others as the most that are asked.
    var renderedText = function (element, limits) {
      var cache = new SAFE_MAP(), items = bare([]), out = '', pending = 0, trailing = false, afterCellTab = false, absorbNewline = false, i, item, keepLead;
      if (!isRendered(element, cache)) return limits ? '' : TEXT_CONTENT(element);
      if (inClosedDetails(element) || inSkipped(element, cache)) return '';
      if (limits && hasInertAncestor(element)) return '';
      if (limits) {
        limits.startHadRendered = hasRenderedBefore(limits.startNode, limits.startOffset, cache, true);
        limits.startHadVisual = hasRenderedBefore(limits.startNode, limits.startOffset, cache, false);
        limits.hasNonBrAny = false;
      }
      if (limits && limits.first) {
        var nf = limits.first;
        if (NODE_KIND(nf) === 3 && nf === limits.startNode && limits.startOffset >= CHARACTER_DATA(nf).length) nf = null;
        if (nf === null) {
          for (var an = limits.startNode; an && an !== element; an = NODE_PARENT(an)) {
            if (NEXT_SIBLING(an)) {
              nf = NEXT_SIBLING(an);
              if (NODE_KIND(nf) === 1 && ELEMENT_LOCAL_NAME(nf) === 'br' && ELEMENT_NAMESPACE(nf) === HTML_NS && !hasRenderedSiblingAfter(nf, cache)) { nf = null; continue; }
              break;
            }
          }
        }
        var nfD = nf && NODE_KIND(nf) === 1 ? styleOf(nf, cache).display : '';
        limits.nextIsBlock = !!(nf && NODE_KIND(nf) === 1 && !isAside(nf, cache) && (ELEMENT_LOCAL_NAME(nf) === 'p' || blockLevel[nfD] === 1 || rowGroup[nfD] === 1 || nfD === 'table-row' || nfD === 'table-cell'));
      }
      if (limits && NODE_KIND(limits.endNode) === 1 && limits.endOffset === childCount(limits.endNode) &&
          LAST_CHILD(limits.endNode) && NODE_KIND(LAST_CHILD(limits.endNode)) === 1 &&
          isBlockBoundary(LAST_CHILD(limits.endNode), cache) && !hasUnselectableOnly(LAST_CHILD(limits.endNode), cache)) {
        limits.endAtBlockTail = true;
      }
      if (!childrenHidden(element) && !skips(element, cache)) collectChildren(element, items, cache, limits);
      if (limits && (((limits.stop === null && limits.endNode === element) || limits.endAtBlockTail) || !hasSelectableAtEnd(limits.endNode, limits.endOffset, cache, element))) {
        if (!hasRenderedAfter(limits.endNode, limits.endOffset, cache)) {
          while (items.length > 0 && items[items.length - 1] && ((items[items.length - 1].collapsible && items[items.length - 1].text === ' ') || items[items.length - 1].crossedBlock || items[items.length - 1].visualOnly)) {
            items.length--;
          }
        }
        while (items.length > 0 && items[items.length - 1] && ((items[items.length - 1].boundary && !items[items.length - 1].keepAtEnd) || items[items.length - 1].openBoundary || items[items.length - 1].crossedBlock || items[items.length - 1].visualOnly)) {
          items.length--;
        }
      }
      var sawBrPlaceholder = false;
      var crossedBlock = false;
      var sawVisualInline = false;
      for (i = 0; i < items.length; i++) {
        item = items[i];
        if (typeof item === 'number') {
          if (item > pending) pending = item;
          continue;
        }
        if (item.visualOnly) {
          sawVisualInline = true;
          continue;
        }
        // The white space around what is out of the flow is that of its own line and of the line it is taken from, which
        // goes on after it: a space before it stays when the line has more, and then one after it goes.
        if (item.aside === 1) {
          if (trailing && !item.follows) out = STRING_SLICE(out, 0, -1);
          item.spaced = trailing && item.follows;
          trailing = false;
          afterCellTab = true;
          crossedBlock = true;
          continue;
        }
        if (item.aside === -1) {
          if (trailing) out = STRING_SLICE(out, 0, -1);
          trailing = false;
          afterCellTab = item.from.spaced;
          continue;
        }
        if (item.crossedBlock) {
          crossedBlock = true;
          sawVisualInline = false;
          if (trailing) { out = STRING_SLICE(out, 0, -1); trailing = false; }
          continue;
        }
        if (item.placeholder) {
          if (item.brPlaceholder) sawBrPlaceholder = true;
          continue;
        }
        if (item.atomic) {
          if (pending > 0 && trailing) out = STRING_SLICE(out, 0, -1);
          trailing = false;
          afterCellTab = false;
          continue;
        }
        if (item.openBoundary) {
          crossedBlock = true;
          sawVisualInline = false;
          if (trailing) { out = STRING_SLICE(out, 0, -1); trailing = false; }
          if ((out !== '' && STRING_SLICE(out, -1) !== '\n') ||
              (out === '' && limits && limits.startHadRendered)) {
            out += '\n';
            afterCellTab = false;
          }
          continue;
        }
        if (item.boundary) {
          crossedBlock = true;
          sawVisualInline = false;
          if (trailing) { out = STRING_SLICE(out, 0, -1); trailing = false; }
          var bCount = item.boundary;
          if (limits && absorbNewline && STRING_SLICE(out, -1) === '\n') bCount--;
          if (bCount > 0) out += STRING_REPEAT('\n', bCount);
          absorbNewline = false;
          afterCellTab = false;
          continue;
        }
        if (item.addBreak) {
          if (out !== '') pending += item.addBreak;
          continue;
        }
        var text = item.text;
        if (item.collapsible && STRING_SLICE(text, 0, 1) === ' ') {
          keepLead = limits && out === '' && pending === 0 && (sawVisualInline || (!crossedBlock && limits.startHadVisual));
          if (!keepLead && (out === '' || trailing || pending > 0 || afterCellTab || STRING_SLICE(out, -1) === '\n')) text = STRING_SLICE(text, 1);
        }
        if (text === '') continue;
        if (pending > 0 && out !== '') {
          if (trailing) out = STRING_SLICE(out, 0, -1);
          var breaks = pending;
          if (limits && absorbNewline && STRING_SLICE(out, -1) === '\n') breaks--;
          if (breaks > 0) out += STRING_REPEAT('\n', breaks);
          trailing = false;
        }
        pending = 0;
        if (!item.collapsible && (text === '\n' || item.cellTab) && trailing) { out = STRING_SLICE(out, 0, -1); trailing = false; }
        out += text;
        trailing = item.collapsible && STRING_SLICE(text, -1) === ' ';
        afterCellTab = !!item.cellTab;
        absorbNewline = (!item.br || !!item.emptyLineBr) && STRING_SLICE(text, -1) === '\n';
      }
      if (trailing && !(limits && pending === 0 && hasRenderedAfter(limits.endNode, limits.endOffset, cache))) out = STRING_SLICE(out, 0, -1);
      if (limits && absorbNewline && STRING_SLICE(out, -1) === '\n' && endsBlock(limits.endNode, limits.endOffset, cache)) out = STRING_SLICE(out, 0, -1);
      if (limits && out === '' && sawBrPlaceholder) out = '\n';
      return out;
    };
    // The light children of a shadow host that its slots show; null where an element hosts no shadow tree.
    SELECTION.slotted = function (element) {
      var sr = shadowRootOf(element);
      return sr ? slottedSet(sr) : null;
    };
    // The text of a selection's range as it is rendered (Selection.toString() and what a copy takes).
    SELECTION.rendered = function (sn, so, en, eo, root) {
      var first, stop, endAtBlockTail = false, path = new SAFE_MAP(), startAncestors = new SAFE_SET(), endAncestors = new SAFE_SET(), firstAncestors = new SAFE_SET(), exitedStart = bare([]), n;
      while (root && NODE_KIND(root) !== 1 && NODE_KIND(root) !== 11) root = NODE_KIND(root) === 9 ? root.documentElement : NODE_PARENT(root);
      if (!root) return '';
      first = nodeAtWithin(sn, so, root);
      if (first) {
        for (n = first; n && n !== root; n = NODE_PARENT(n)) {
          MAP_SET(path, NODE_PARENT(n), n);
          SET_ADD(firstAncestors, n);
        }
        if (n === null) return '';
      }
      for (n = sn; n && n !== root; n = NODE_PARENT(n)) {
        SET_ADD(startAncestors, n);
        if (NODE_KIND(n) === 1 && !SET_HAS(firstAncestors, n)) exitedStart[exitedStart.length] = n;
      }
      if (!first && exitedStart.length === 0) return '';
      for (n = en; n && n !== root; n = NODE_PARENT(n)) SET_ADD(endAncestors, n);
      stop = nodeAtWithin(en, eo, root);
      return renderedText(root, { __proto__: null, path: path, first: first, startNode: sn, startOffset: so, endNode: en, endOffset: eo, stop: stop, endAtBlockTail: false, done: false, startAncestors: startAncestors, endAncestors: endAncestors, exitedStart: exitedStart, exitedRowActive: null });
    };
    OBJECT_DEFINE_PROPERTY(g.HTMLElement.prototype, 'innerText', {
      get: function () { return renderedText(this, null); },
      set: function (value) {
        value = native.trustedInnerText(this, value);
        REFLECT_APPLY(replaceChildren, this, [textFragment(this, value === null ? '' : value)]);
      },
      configurable: true, enumerable: true
    });
    OBJECT_DEFINE_PROPERTY(g.HTMLElement.prototype, 'outerText', {
      get: function () { return renderedText(this, null); },
      set: function (value) {
        var parent = NODE_PARENT(this), beside;
        if (!parent) throw new g.DOMException('The element has no parent.', 'NoModificationAllowedError');
        var fragment = textFragment(this, value === null ? '' : value), prev = PREVIOUS_SIBLING(this), next = NEXT_SIBLING(this);
        // As the standard: the text joins a Text node next to it, and a replacement of nothing leaves one empty Text node.
        if (!FIRST_CHILD(fragment)) APPEND_CHILD(fragment, CREATE_TEXT(OWNER(this), ''));
        REPLACE_CHILD(parent, fragment, this);
        if (next && NODE_KIND(next) === 3 && (beside = PREVIOUS_SIBLING(next)) && NODE_KIND(beside) === 3) {
          APPEND_DATA(beside, CHARACTER_DATA(next));
          REMOVE_CHILD(parent, next);
        }
        if (prev && NODE_KIND(prev) === 3 && (beside = NEXT_SIBLING(prev)) && NODE_KIND(beside) === 3) {
          APPEND_DATA(prev, CHARACTER_DATA(beside));
          REMOVE_CHILD(parent, beside);
        }
      },
      configurable: true, enumerable: true
    });
  })();
