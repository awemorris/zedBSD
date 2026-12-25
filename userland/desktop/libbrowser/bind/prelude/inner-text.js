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
    var shadowRootOf = function (element) {
      var sr = WEAK_MAP_GET(SHADOW_ROOTS, element);
      if (sr !== undefined) return sr;
      return SHADOW_ROOT_GET ? SHADOW_ROOT_GET(element) : null;
    };
    var slottedSet = function (sr) {
      var set = new SAFE_SET(), stack = [], cur, i, nodes;
      if (!SLOT_ASSIGNED) return set;
      for (cur = sr.firstChild; cur; cur = cur.nextSibling) stack[stack.length] = cur;
      while (stack.length > 0) {
        cur = stack[stack.length - 1];
        stack.length--;
        if (NODE_KIND(cur) !== 1) continue;
        if (cur.localName === 'slot' && cur.namespaceURI === HTML_NS) {
          nodes = SLOT_ASSIGNED(cur, { __proto__: null, flatten: true });
          for (i = 0; i < nodes.length; i++) SET_ADD(set, nodes[i]);
        }
        for (cur = cur.firstChild; cur; cur = cur.nextSibling) stack[stack.length] = cur;
      }
      return set;
    };
    var HTML_NS = 'http://www.w3.org/1999/xhtml';
    var isClosedDetails = function (element) {
      return element.localName === 'details' && element.namespaceURI === HTML_NS && !ELEMENT_HAS_ATTRIBUTE(element, 'open');
    };
    var firstSummary = function (details) {
      for (var c = details.firstChild; c; c = c.nextSibling) {
        if (NODE_KIND(c) === 1 && c.localName === 'summary' && c.namespaceURI === HTML_NS) return c;
      }
      return null;
    };
    var isInertElement = function (element) {
      return element.namespaceURI === HTML_NS && ELEMENT_HAS_ATTRIBUTE(element, 'inert');
    };
    var inClosedDetails = function (element) {
      for (var n = element, p; n; n = p) {
        p = NODE_PARENT(n);
        if (p && NODE_KIND(p) === 1 && isClosedDetails(p) && n !== firstSummary(p)) return true;
        if (!p && NODE_KIND(n) === 11) p = n.host;
      }
      return false;
    };
    var hasInertAncestor = function (element) {
      for (var n = element; n; n = NODE_PARENT(n) || (NODE_KIND(n) === 11 ? n.host : null)) {
        if (NODE_KIND(n) === 1 && isInertElement(n)) return true;
      }
      return false;
    };
    // A fragment of the text with a <br> in place of each line break (an empty part makes no Text).
    var textFragment = function (element, value) {
      var doc = element.ownerDocument, fragment = doc.createDocumentFragment(), parts = String(value).split(/\r\n|\r|\n/);
      for (var i = 0; i < parts.length; i++) {
        if (i > 0) fragment.appendChild(doc.createElement('br'));
        if (parts[i] !== '') fragment.appendChild(doc.createTextNode(parts[i]));
      }
      return fragment;
    };
    var blockLevel = { 'block': 1, 'flex': 1, 'grid': 1, 'list-item': 1, 'table': 1, 'table-caption': 1, 'flow-root': 1, '-webkit-box': 1 };
    var rowGroup = { 'table-row-group': 1, 'table-header-group': 1, 'table-footer-group': 1 };
    var styleOf = function (element, cache) {
      var s = MAP_GET(cache, element);
      if (s === undefined) { s = GET_COMPUTED_STYLE(element); MAP_SET(cache, element, s); }
      return s;
    };
    // What these elements hold is for a browser without them (or is a control's value): none of it has a box.
    var replaced = { __proto__: null, 'progress': 1, 'meter': 1, 'textarea': 1, 'canvas': 1, 'video': 1, 'iframe': 1 };
    var childrenHidden = function (element) {
      return replaced[element.localName] === 1 && element.namespaceURI === 'http://www.w3.org/1999/xhtml';
    };
    // Whether the element has a box: it and each ancestor (through the shadow host) has a display other than none, and no
    // ancestor hides its children.
    var isRendered = function (element, cache) {
      if (!element.isConnected) return false;
      for (var n = element; n; n = NODE_PARENT(n) || (NODE_KIND(n) === 11 ? n.host : null)) {
        if (NODE_KIND(n) !== 1) continue;
        if (styleOf(n, cache).display === 'none') return false;
        if (n !== element && childrenHidden(n)) return false;
      }
      return true;
    };
    var cellUnselectable = function (element, cache, limits) {
      return !!limits && styleOf(element, cache).userSelect === 'none' && !isEditable(element);
    };
    var sibling = function (element, wanted, cache, limits) {
      for (var s = element.nextElementSibling; s; s = s.nextElementSibling) {
        var d = styleOf(s, cache).display;
        if (wanted[d] === 1) {
          if (wanted === cellOnly && cellUnselectable(s, cache, limits)) continue;
          return true;
        }
        if (wanted === rowOnly && rowGroup[d] === 1) {
          for (var r = s.firstElementChild; r; r = r.nextElementSibling) if (styleOf(r, cache).display === 'table-row') return true;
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
    var transformed = function (text, transform) {
      if (transform === 'uppercase') return text.toUpperCase();
      if (transform === 'lowercase') return text.toLowerCase();
      if (transform === 'capitalize') return text.replace(/(^|[^\p{L}\p{N}'’])(\p{L})/gu, function (m, a, b) { return a + b.toUpperCase(); });
      return text;
    };
    // The first node a range covers from its boundary on: the Text or the child at the offset, else what follows the container (or null).
    var nodeAt = function (node, offset) {
      if (node.nodeType !== 1 && node.nodeType !== 9 && node.nodeType !== 11) return node;
      if (offset < node.childNodes.length) return node.childNodes[offset];
      for (; node; node = NODE_PARENT(node)) if (node.nextSibling) return node.nextSibling;
      return null;
    };
    var hasNonEmptyText = function (node) {
      var stack = [], cur, c;
      for (c = node.firstChild; c; c = c.nextSibling) stack[stack.length] = c;
      while (stack.length > 0) {
        cur = stack[stack.length - 1];
        stack.length--;
        if (cur.nodeType === 3 || cur.nodeType === 4) {
          if (cur.data.length > 0) return true;
        } else if (cur.nodeType === 1) {
          for (c = cur.firstChild; c; c = c.nextSibling) stack[stack.length] = c;
        }
      }
      return false;
    };
    // Finishes one element after its children have been collected.
    var finishElement = function (node, d, name, closeCount, rowStart, blockStart, items, cache, limits) {
      if (limits && limits.done) return;
      if (d === 'table-cell' && sibling(node, cellOnly, cache, limits)) items[items.length] = { text: '\t', collapsible: false };
      if (d === 'table-row') {
        if (limits) {
          var ri, hasContent = false, firstContent = rowStart;
          for (ri = rowStart; ri < items.length; ri++) {
            if (typeof items[ri] !== 'number' && !items[ri].addBreak && items[ri].text !== '\t' && items[ri].text !== '') {
              if (!hasContent) firstContent = ri;
              hasContent = true;
            }
          }
          if (!hasContent) {
            items.length = rowStart;
          } else {
            if (firstContent > rowStart) {
              var drop = firstContent - rowStart;
              for (ri = rowStart; ri < items.length - drop; ri++) items[ri] = items[ri + drop];
              items.length -= drop;
            }
            if (rowFollows(node, cache)) items[items.length] = 1;
          }
        } else if (rowFollows(node, cache)) {
          items[items.length] = { text: '\n', collapsible: false };
        }
      }
      if (closeCount) {
        if (limits) {
          var hasVisible = false, bi;
          for (bi = blockStart; bi < items.length; bi++) {
            if (typeof items[bi] !== 'number' && !items[bi].addBreak && items[bi].text !== '') { hasVisible = true; break; }
          }
          if (!hasVisible) {
            if (name === 'p' && hasNonEmptyText(node)) items[items.length] = { addBreak: 1 };
          } else if (items.length > blockStart && items[items.length - 1] && items[items.length - 1].br) {
            var hasBeforeBr = false;
            for (bi = blockStart; bi < items.length - 1; bi++) {
              if (typeof items[bi] !== 'number' && !items[bi].addBreak && items[bi].text !== '') { hasBeforeBr = true; break; }
            }
            if (hasBeforeBr) {
              items.length--;
              items[items.length] = closeCount;
            } else {
              items[items.length - 1].emptyLineBr = true;
            }
          } else {
            items[items.length] = closeCount;
          }
        } else {
          items[items.length] = closeCount;
        }
      }
    };
    // Computes the initial child traversal state for an element (handling closed <details> and shadow DOM slotting).
    var childFrame = function (node, d, name, closeCount, rowStart, blockStart, isRoot, limits) {
      if (NODE_KIND(node) === 1 && isClosedDetails(node)) {
        var sum = firstSummary(node);
        var start = limits && MAP_GET(limits.path, node);
        var next = (sum && (!start || start === sum)) ? sum : null;
        return { __proto__: null, node: node, nextChild: next, onlyChild: true, slotted: null, d: d, name: name, closeCount: closeCount, rowStart: rowStart, blockStart: blockStart, isRoot: isRoot };
      }
      var sr = NODE_KIND(node) === 1 ? shadowRootOf(node) : null;
      var slotted = sr ? slottedSet(sr) : null;
      var c = (limits && MAP_GET(limits.path, node)) || node.firstChild;
      return { __proto__: null, node: node, nextChild: c, onlyChild: false, slotted: slotted, d: d, name: name, closeCount: closeCount, rowStart: rowStart, blockStart: blockStart, isRoot: isRoot };
    };
    // Iteratively collects the items of root's children using an explicit stack (safe at depth 20000+).
    var collectChildren = function (root, items, cache, limits) {
      var stack = [childFrame(root, '', '', 0, -1, -1, true, limits)];
      while (stack.length > 0 && !(limits && limits.done)) {
        var f = stack[stack.length - 1];
        var node = f.nextChild;
        if (!node) {
          stack.length--;
          if (!f.isRoot) finishElement(f.node, f.d, f.name, f.closeCount, f.rowStart, f.blockStart, items, cache, limits);
          continue;
        }
        f.nextChild = f.onlyChild ? null : node.nextSibling;
        if (f.slotted && !SET_HAS(f.slotted, node)) {
          if (limits && node === limits.stop) { limits.done = true; break; }
          continue;
        }
        if (limits && node === limits.stop) {
          limits.done = true;
          if (node !== limits.endNode) break;
        }
        var t = node.nodeType, style, d, name, openCount, closeCount, from, to;
        if (t === 3 || t === 4) {
          var parent = node.parentNode;
          if (!parent || parent.nodeType !== 1) { if (parent && parent.host) parent = parent.host; else continue; }
          style = styleOf(parent, cache);
          if (style.visibility !== 'visible') continue;
          if (limits && styleOf(node.assignedSlot || parent, cache).userSelect === 'none' && !isEditable(parent)) continue;
          from = 0;
          to = node.data.length;
          if (limits && node === limits.startNode) from = limits.startOffset;
          if (limits && node === limits.endNode) to = limits.endOffset;
          var data = transformed(STRING_SLICE(node.data, from, to), style.textTransform), ws = style.whiteSpace;
          if (ws === 'pre' || ws === 'pre-wrap' || ws === 'break-spaces') items[items.length] = { text: data, collapsible: false };
          else if (ws === 'pre-line') items[items.length] = { text: data.replace(/[ \t\f\r]+/g, ' ').replace(/ ?\n ?/g, '\n'), collapsible: true };
          else items[items.length] = { text: data.replace(/[ \t\n\r\f]+/g, ' '), collapsible: true };
          continue;
        }
        if (t !== 1) continue;
        style = styleOf(node, cache);
        d = style.display;
        name = node.localName;
        if (d === 'none' || (limits && name === 'select')) continue;
        openCount = (name === 'p' && !limits) ? 2 : (blockLevel[d] === 1 ? 1 : 0);
        closeCount = name === 'p' ? 2 : (blockLevel[d] === 1 ? 1 : 0);
        if (openCount) items[items.length] = openCount;
        if (limits && isInertElement(node)) {
          if (closeCount) items[items.length] = closeCount;
          continue;
        }
        if (d === 'table-cell' && cellUnselectable(node, cache, limits)) continue;
        var rowStart = d === 'table-row' && limits ? items.length : -1;
        var blockStart = closeCount && limits ? items.length : -1;
        if (name === 'br' && node.namespaceURI === HTML_NS && !(limits && style.userSelect === 'none' && !isEditable(node))) items[items.length] = { text: '\n', collapsible: false, br: true };
        if (!childrenHidden(node) && node.firstChild) {
          stack[stack.length] = childFrame(node, d, name, closeCount, rowStart, blockStart, false, limits);
        } else {
          finishElement(node, d, name, closeCount, rowStart, blockStart, items, cache, limits);
        }
      }
    };
    // Whether an element forms a line/block boundary for rendered whitespace collapsing.
    var isBlockBoundary = function (element, cache) {
      var d = styleOf(element, cache).display;
      return element.localName === 'p' || blockLevel[d] === 1 || d === 'table-row' || d === 'table-cell' || rowGroup[d] === 1;
    };
    // Classifies the trailing character of a text slice for leading-space collapsing:
    // 1 = non-space rendered char (keep following space), -1 = line break or collapsible space (drop following space), 0 = empty/invisible.
    var textBeforeState = function (node, endOffset, cache) {
      var parent = node.parentNode, style, ws, slice, ch;
      if (endOffset <= 0) return 0;
      if (!parent || parent.nodeType !== 1) { if (parent && parent.host) parent = parent.host; else return 0; }
      style = styleOf(parent, cache);
      if (style.visibility !== 'visible') return 0;
      slice = node.data.slice(0, endOffset);
      if (slice.length === 0) return 0;
      ch = slice.charAt(slice.length - 1);
      ws = style.whiteSpace;
      if (ws === 'pre' || ws === 'pre-wrap' || ws === 'break-spaces') return ch === '\n' ? -1 : 1;
      if (ws === 'pre-line') return (ch === '\n' || /[ \t\f\r]/.test(ch)) ? -1 : 1;
      return /[ \t\n\r\f]/.test(ch) ? -1 : 1;
    };
    // Classifies a text slice after a selection end for trailing-space collapsing:
    // 1 = non-space rendered char follows on the same line (keep trailing space), -1 = line break follows (drop), 0 = only collapsible spaces/invisible.
    var textAfterState = function (node, startOffset, cache) {
      var parent = node.parentNode, style, ws, slice, i, ch;
      if (startOffset >= node.data.length) return 0;
      if (!parent || parent.nodeType !== 1) { if (parent && parent.host) parent = parent.host; else return 0; }
      style = styleOf(parent, cache);
      if (style.visibility !== 'visible') return 0;
      slice = node.data.slice(startOffset);
      if (slice.length === 0) return 0;
      ws = style.whiteSpace;
      if (ws === 'pre' || ws === 'pre-wrap' || ws === 'break-spaces') return slice.charAt(0) === '\n' ? -1 : 1;
      if (ws === 'pre-line') {
        for (i = 0; i < slice.length; i++) {
          ch = slice.charAt(i);
          if (ch === '\n') return -1;
          if (!/[ \t\f\r]/.test(ch)) return 1;
        }
        return 0;
      }
      return /[^ \t\n\r\f]/.test(slice) ? 1 : 0;
    };
    // Whether rendered non-space content immediately precedes (sn, so) on the same line (so a leading space in the selection is rendered).
    var hasRenderedBefore = function (sn, so, cache) {
      var cur, st, d, p;
      if (sn.nodeType === 3 || sn.nodeType === 4) {
        st = textBeforeState(sn, so, cache);
        if (st !== 0) return st > 0;
        cur = sn;
      } else if (sn.nodeType === 1 || sn.nodeType === 9 || sn.nodeType === 11) {
        if (so > 0) {
          cur = sn.childNodes[so - 1];
        } else {
          if (sn.nodeType === 1 && isBlockBoundary(sn, cache)) return false;
          cur = sn;
        }
      } else {
        return false;
      }
      // Step backward in tree order within the enclosing block.
      if (cur === sn) {
        for (;;) {
          if (cur.previousSibling) { cur = cur.previousSibling; break; }
          p = NODE_PARENT(cur);
          if (!p || p.nodeType !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      while (cur) {
        if (cur.nodeType === 3 || cur.nodeType === 4) {
          st = textBeforeState(cur, cur.data.length, cache);
          if (st !== 0) return st > 0;
        } else if (cur.nodeType === 1) {
          d = styleOf(cur, cache).display;
          if (d !== 'none') {
            if (isBlockBoundary(cur, cache)) return false;
            if (cur.localName === 'br' && cur.namespaceURI === 'http://www.w3.org/1999/xhtml') return false;
            if (!childrenHidden(cur) && cur.lastChild) { cur = cur.lastChild; continue; }
          }
        }
        for (;;) {
          if (cur.previousSibling) { cur = cur.previousSibling; break; }
          p = NODE_PARENT(cur);
          if (!p || p.nodeType !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      return false;
    };
    // Whether rendered non-space content follows (en, eo) on the same line (so a trailing space in the selection is rendered).
    var hasRenderedAfter = function (en, eo, cache) {
      var cur, st, d, p;
      if (en.nodeType === 3 || en.nodeType === 4) {
        st = textAfterState(en, eo, cache);
        if (st !== 0) return st > 0;
        cur = en;
      } else if (en.nodeType === 1 || en.nodeType === 9 || en.nodeType === 11) {
        if (eo < en.childNodes.length) {
          cur = en.childNodes[eo];
        } else {
          if (en.nodeType === 1 && isBlockBoundary(en, cache)) return false;
          cur = en;
        }
      } else {
        return false;
      }
      // Step forward in tree order within the enclosing block.
      if (cur === en) {
        for (;;) {
          if (cur.nextSibling) { cur = cur.nextSibling; break; }
          p = NODE_PARENT(cur);
          if (!p || p.nodeType !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      while (cur) {
        if (cur.nodeType === 3 || cur.nodeType === 4) {
          st = textAfterState(cur, 0, cache);
          if (st !== 0) return st > 0;
        } else if (cur.nodeType === 1) {
          d = styleOf(cur, cache).display;
          if (d !== 'none') {
            if (isBlockBoundary(cur, cache)) return false;
            if (cur.localName === 'br' && cur.namespaceURI === 'http://www.w3.org/1999/xhtml') return false;
            if (!childrenHidden(cur) && cur.firstChild) { cur = cur.firstChild; continue; }
          }
        }
        for (;;) {
          if (cur.nextSibling) { cur = cur.nextSibling; break; }
          p = NODE_PARENT(cur);
          if (!p || p.nodeType !== 1 || isBlockBoundary(p, cache)) return false;
          cur = p;
        }
      }
      return false;
    };
    // The rendered text of the element: the items joined, the breaks at the ends dropped and the others as the most that are asked.
    var renderedText = function (element, limits) {
      var cache = new SAFE_MAP(), items = [], out = '', pending = 0, trailing = false, absorbNewline = false, i, item, keepLead;
      if (!isRendered(element, cache)) return limits ? '' : element.textContent;
      if (inClosedDetails(element)) return '';
      if (limits && hasInertAncestor(element)) return '';
      if (!childrenHidden(element)) collectChildren(element, items, cache, limits);
      for (i = 0; i < items.length; i++) {
        item = items[i];
        if (typeof item === 'number') {
          if (item > pending) pending = item;
          continue;
        }
        if (item.addBreak) {
          if (out !== '') pending += item.addBreak;
          continue;
        }
        var text = item.text;
        if (item.collapsible && text.charAt(0) === ' ') {
          keepLead = limits && out === '' && pending === 0 && hasRenderedBefore(limits.startNode, limits.startOffset, cache);
          if (!keepLead && (out === '' || trailing || pending > 0 || out.charAt(out.length - 1) === '\n')) text = text.slice(1);
        }
        if (text === '') continue;
        if (pending > 0 && out !== '') {
          if (trailing) out = out.slice(0, -1);
          var breaks = pending;
          if (limits && absorbNewline && out.charAt(out.length - 1) === '\n') breaks--;
          if (breaks > 0) out += '\n'.repeat(breaks);
          trailing = false;
        }
        pending = 0;
        if (!item.collapsible && text === '\n' && trailing) { out = out.slice(0, -1); trailing = false; }
        out += text;
        trailing = item.collapsible && text.charAt(text.length - 1) === ' ';
        absorbNewline = (!item.br || !!item.emptyLineBr) && text.charAt(text.length - 1) === '\n';
      }
      if (trailing && !(limits && pending === 0 && hasRenderedAfter(limits.endNode, limits.endOffset, cache))) out = out.slice(0, -1);
      return out;
    };
    // The text of a selection's range as it is rendered (Selection.toString() and what a copy takes).
    SELECTION.rendered = function (sn, so, en, eo, root) {
      var first = nodeAt(sn, so), path = new SAFE_MAP(), n;
      while (root && root.nodeType !== 1) root = root.nodeType === 9 ? root.documentElement : root.parentNode;
      if (!first || !root) return '';
      for (n = first; n && n !== root; n = NODE_PARENT(n)) MAP_SET(path, NODE_PARENT(n), n);
      if (n === null) return '';
      return renderedText(root, { path: path, startNode: sn, startOffset: so, endNode: en, endOffset: eo, stop: nodeAt(en, eo), done: false });
    };
    OBJECT_DEFINE_PROPERTY(g.HTMLElement.prototype, 'innerText', {
      get: function () { return renderedText(this, null); },
      set: function (value) {
        REFLECT_APPLY(replaceChildren, this, [textFragment(this, value === null ? '' : value)]);
      },
      configurable: true, enumerable: true
    });
    OBJECT_DEFINE_PROPERTY(g.HTMLElement.prototype, 'outerText', {
      get: function () { return renderedText(this, null); },
      set: function (value) {
        var parent = this.parentNode;
        if (!parent) throw new g.DOMException('The element has no parent.', 'NoModificationAllowedError');
        var fragment = textFragment(this, value === null ? '' : value), prev = this.previousSibling, next = this.nextSibling;
        // As the standard: the text joins a Text node next to it, and a replacement of nothing leaves one empty Text node.
        if (!fragment.firstChild) fragment.appendChild(this.ownerDocument.createTextNode(''));
        parent.replaceChild(fragment, this);
        if (next && next.nodeType === 3 && next.previousSibling && next.previousSibling.nodeType === 3) {
          next.previousSibling.appendData(next.data);
          parent.removeChild(next);
        }
        if (prev && prev.nodeType === 3 && prev.nextSibling && prev.nextSibling.nodeType === 3) {
          prev.appendData(prev.nextSibling.data);
          parent.removeChild(prev.nextSibling);
        }
      },
      configurable: true, enumerable: true
    });
  })();
