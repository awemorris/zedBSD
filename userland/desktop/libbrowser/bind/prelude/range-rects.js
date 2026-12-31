// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Range.getClientRects() and getBoundingClientRect(): the rectangles of the text the range covers, one for each line of each text node (only the part of a node the range holds), the boxes of the outermost elements the whole of which it holds, and a collapsed range in a text is the caret's place (zero wide, or in a vertical line zero tall)
  if (typeof g.Range === 'function' && typeof g.DOMRect === 'function' && !g.Range.prototype.getBoundingClientRect) (function () {
    var boxesOf = g.Element.prototype.getClientRects, BEFORE = g.Range.START_TO_START, AFTER = g.Range.END_TO_END;
    function rects(range) {
      var out = [], start = range.startContainer, end = range.endContainer, root, walker, node, probe, from, to, held = null, list, i;
      function add(text, first, last) {
        var list = native.textRects ? native.textRects(text, first, last) : null, i, r;
        if (!list) {
          // Preserved line feeds alone are in no line's text: their place is the caret's before them, zero wide.
          r = native.caretRect && /^\n+$/.test(text.data.substring(first, last)) ? native.caretRect(text, first) : null;
          if (r) { out.push(new g.DOMRect(r[0], r[1], r[3], r[2])); return; }
          r = native.nodeRect(text);
          if (r) out.push(new g.DOMRect(r[0], r[1], r[2], r[3]));
          return;
        }
        for (i = 0; i + 3 < list.length; i += 4) out.push(new g.DOMRect(list[i], list[i + 1], list[i + 2], list[i + 3]));
      }
      if (range.collapsed) {
        if (start.nodeType === 3 && native.caretRect) {
          var c = native.caretRect(start, range.startOffset), n;
          if (c) {
            out.push(new g.DOMRect(c[0], c[1], c[3], c[2]));
          } else if ((n = native.nodeRect(start))) {
            out.push(new g.DOMRect(n[0], n[1], 0, n[3]));
          }
        }
        return out;
      }
      root = range.commonAncestorContainer;
      if (root.nodeType === 3) { add(root, range.startOffset, range.endOffset); return out; }
      walker = document.createTreeWalker(root, 5);
      probe = document.createRange();
      while ((node = walker.nextNode())) {
        if (node.nodeType === 1) {
          if (node === root || (held && held.contains(node))) continue;
          probe.selectNode(node);
          if (range.compareBoundaryPoints(BEFORE, probe) > 0 || range.compareBoundaryPoints(AFTER, probe) < 0) continue;
          held = node;
          list = boxesOf.call(node);
          for (i = 0; i < list.length; i++) out.push(list[i]);
          continue;
        }
        from = 0;
        to = node.data.length;
        if (node === start) {
          from = range.startOffset;
        } else if (node !== end) {
          probe.selectNodeContents(node);
          if (range.compareBoundaryPoints(BEFORE, probe) > 0 || range.compareBoundaryPoints(AFTER, probe) < 0) continue;
        } else {
          probe.selectNodeContents(node);
          if (range.compareBoundaryPoints(BEFORE, probe) > 0) continue;
        }
        if (node === end) to = range.endOffset;
        if (to > from) add(node, from, to);
      }
      return out;
    }
    def(g.Range.prototype, 'getClientRects', function getClientRects() { return native.rectList ? native.rectList(rects(this)) : rects(this); });
    def(g.Range.prototype, 'getBoundingClientRect', function getBoundingClientRect() {
      var list = rects(this), x0 = 0, y0 = 0, x1 = 0, y1 = 0, i;
      for (i = 0; i < list.length; i++) {
        if (i === 0) { x0 = list[i].left; y0 = list[i].top; x1 = list[i].right; y1 = list[i].bottom; continue; }
        x0 = Math.min(x0, list[i].left); y0 = Math.min(y0, list[i].top);
        x1 = Math.max(x1, list[i].right); y1 = Math.max(y1, list[i].bottom);
      }
      return new g.DOMRect(x0, y0, x1 - x0, y1 - y0);
    });
  })();
