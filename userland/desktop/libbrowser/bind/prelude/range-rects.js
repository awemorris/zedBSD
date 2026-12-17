// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Range.getClientRects() and getBoundingClientRect(): the rectangles of the text nodes the range covers (whole nodes)
  if (typeof g.Range === 'function' && typeof g.DOMRect === 'function' && !g.Range.prototype.getBoundingClientRect) (function () {
    function rects(range) {
      var out = [], start = range.startContainer, end = range.endContainer;
      function add(node) {
        var r = native.nodeRect(node);
        if (r) out.push(new g.DOMRect(r[0], r[1], r[2], r[3]));
      }
      if (start === end && start.nodeType === 3) { add(start); return out; }
      var walker = document.createTreeWalker(range.commonAncestorContainer, 4), node;
      while ((node = walker.nextNode())) {
        if (typeof range.intersectsNode !== 'function' || range.intersectsNode(node)) add(node);
      }
      return out;
    }
    def(g.Range.prototype, 'getClientRects', function getClientRects() { return rects(this); });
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
