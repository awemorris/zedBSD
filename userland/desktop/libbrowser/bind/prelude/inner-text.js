// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLElement.innerText and outerText: the text as it is rendered (an approximation of the HTML standard's rendered text collection)
  (function () {
    if (typeof g.HTMLElement !== 'function' || 'innerText' in g.HTMLElement.prototype) return;
    var replaceChildren = g.Element.prototype.replaceChildren;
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
      var s = cache.get(element);
      if (s === undefined) { s = g.getComputedStyle(element); cache.set(element, s); }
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
      for (var n = element; n; n = n.parentNode || n.host) {
        if (n.nodeType !== 1) continue;
        if (styleOf(n, cache).display === 'none') return false;
        if (n !== element && childrenHidden(n)) return false;
      }
      return true;
    };
    var sibling = function (element, wanted, cache) {
      for (var s = element.nextElementSibling; s; s = s.nextElementSibling) {
        var d = styleOf(s, cache).display;
        if (wanted[d] === 1) return true;
        if (wanted === rowOnly && rowGroup[d] === 1) {
          for (var r = s.firstElementChild; r; r = r.nextElementSibling) if (styleOf(r, cache).display === 'table-row') return true;
        }
      }
      return false;
    };
    var cellOnly = { 'table-cell': 1 }, rowOnly = { 'table-row': 1 };
    // Whether a row follows the element in its table.
    var rowFollows = function (element, cache) {
      for (var n = element; n && n.nodeType === 1; n = n.parentElement) {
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
      for (; node; node = node.parentNode) if (node.nextSibling) return node.nextSibling;
      return null;
    };
    // The value of user-select used for an element: text in what is edited, else the computed value, auto taking that of what
    // holds it in the flat tree (text at the top).
    var userSelectOf = function (element, cache) {
      for (var n = element; n; n = n.assignedSlot || n.parentNode || n.host) {
        if (n.nodeType !== 1) continue;
        if (isEditable(n)) return 'text';
        var value = styleOf(n, cache).userSelect;
        if (value && value !== 'auto') return value;
      }
      return 'text';
    };
    // Collects the items of the node's children: with the limits of a selection, from the child its start is in and up to its end.
    var collectChildren = function (node, items, cache, limits) {
      var c = limits && limits.path.get(node) || node.firstChild;
      for (; c && !(limits && limits.done); c = c.nextSibling) collect(c, items, cache, limits);
    };
    // Collects the items of the node: strings of text, and numbers for the required line breaks between blocks (limits: null for innerText).
    var collect = function (node, items, cache, limits) {
      var t = node.nodeType, style, d, name, count, from = 0, to;
      if (limits && node === limits.stop) {
        limits.done = true;
        if (node !== limits.endNode) return;
      }
      if (t === 3 || t === 4) {
        var parent = node.parentNode;
        if (!parent || parent.nodeType !== 1) { if (parent && parent.host) parent = parent.host; else return; }
        style = styleOf(parent, cache);
        if (style.visibility !== 'visible') return;
        // A selection takes no text the page keeps from being selected (innerText does).
        if (limits && userSelectOf(node.assignedSlot || parent, cache) === 'none') return;
        to = node.data.length;
        if (limits && node === limits.startNode) from = limits.startOffset;
        if (limits && node === limits.endNode) to = limits.endOffset;
        var data = transformed(node.data.slice(from, to), style.textTransform), ws = style.whiteSpace;
        if (ws === 'pre' || ws === 'pre-wrap' || ws === 'break-spaces') items.push({ text: data, collapsible: false });
        else if (ws === 'pre-line') items.push({ text: data.replace(/[ \t\f\r]+/g, ' ').replace(/ ?\n ?/g, '\n'), collapsible: true });
        else items.push({ text: data.replace(/[ \t\n\r\f]+/g, ' '), collapsible: true });
        return;
      }
      if (t !== 1) return;
      style = styleOf(node, cache);
      d = style.display;
      name = node.localName;
      if (d === 'none' || (limits && name === 'select' /* a selection takes nothing of it */)) return;
      count = name === 'p' ? 2 : (blockLevel[d] === 1 ? 1 : 0);
      if (count) items.push(count);
      // A line break the page keeps from being selected is no character of a selection either.
      if (name === 'br' && node.namespaceURI === 'http://www.w3.org/1999/xhtml' && !(limits && userSelectOf(node, cache) === 'none')) items.push({ text: '\n', collapsible: false });
      if (!childrenHidden(node)) collectChildren(node, items, cache, limits);
      if (limits && limits.done) return;
      if (d === 'table-cell' && sibling(node, cellOnly, cache)) items.push({ text: '\t', collapsible: false });
      if (d === 'table-row' && rowFollows(node, cache)) items.push({ text: '\n', collapsible: false });
      if (count) items.push(count);
    };
    // The rendered text of the element: the items joined, the breaks at the ends dropped and the others as the most that are asked.
    var renderedText = function (element, limits) {
      var cache = new Map(), items = [], out = '', pending = 0, trailing = false, i, item;
      if (!isRendered(element, cache)) return limits ? '' : element.textContent;
      if (!childrenHidden(element)) collectChildren(element, items, cache, limits);
      for (i = 0; i < items.length; i++) {
        item = items[i];
        if (typeof item === 'number') {
          if (item > pending) pending = item;
          continue;
        }
        var text = item.text;
        if (item.collapsible && text.charAt(0) === ' ' && (out === '' || trailing || pending > 0 || out.charAt(out.length - 1) === '\n')) text = text.slice(1);
        if (text === '') continue;
        if (pending > 0 && out !== '') {
          if (trailing) out = out.slice(0, -1);
          out += '\n'.repeat(pending);
          trailing = false;
        }
        pending = 0;
        if (!item.collapsible && text === '\n' && trailing) { out = out.slice(0, -1); trailing = false; }
        out += text;
        trailing = item.collapsible && text.charAt(text.length - 1) === ' ';
      }
      if (trailing) out = out.slice(0, -1);
      return out;
    };
    // The text of a selection's range as it is rendered (Selection.toString() and what a copy takes).
    SELECTION.rendered = function (sn, so, en, eo, root) {
      var first = nodeAt(sn, so), path = new Map(), n;
      while (root && root.nodeType !== 1) root = root.nodeType === 9 ? root.documentElement : root.parentNode;
      if (!first || !root) return '';
      for (n = first; n && n !== root; n = n.parentNode) path.set(n.parentNode, n);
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
