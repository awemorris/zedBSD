// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- A boundary point as it is seen from outside shadow trees, and the shadow roots an options argument lets a point be in
  // (the two used by caretPositionFromPoint() here and by the Selection of selection.js).
  var RETARGET_POINT = null, ALLOWED_ROOTS = null;
  if (typeof g.Node === 'function' && typeof g.ShadowRoot === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var ROOT = UNCURRY(g.Node.prototype.getRootNode), PARENT_NODE = getter(g.Node.prototype, 'parentNode'),
        PREVIOUS_SIBLING = getter(g.Node.prototype, 'previousSibling'), SHADOW_HOST = getter(g.ShadowRoot.prototype, 'host');
    // Whether a value is a ShadowRoot of this window, whatever its prototype says (the host getter takes no other).
    function isShadowRoot(value) {
      try { SHADOW_HOST(value); return true; } catch (e) { return false; }
    }
    // Moves a boundary point out of every shadow tree that is not in allowed (a set), to its host's place in the host's parent
    // (after the host with past), and gives [node, offset]; null where a host has no parent.
    RETARGET_POINT = function (node, offset, allowed, past) {
      var root, host, child;
      for (root = ROOT(node); isShadowRoot(root) && !SET_HAS(allowed, root); root = ROOT(node)) {
        host = SHADOW_HOST(root);
        node = PARENT_NODE(host);
        if (!node) return null;
        offset = past ? 1 : 0;
        for (child = PREVIOUS_SIBLING(host); child; child = PREVIOUS_SIBLING(child)) offset++;
      }
      return [node, offset];
    };
    // The shadow roots an options argument (of the dictionary named type) lets a point be in, and the ones around them, as
    // a set; name begins the message of the TypeError for one that is not.
    ALLOWED_ROOTS = function (options, name, type) {
      var allowed = new SAFE_SET(), roots, root;
      if (options === undefined || options === null) return allowed;
      if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError(name + "The provided value is not of type '" + type + "'.");
      roots = options.shadowRoots;
      if (roots === undefined) return allowed;
      if (roots === null || (typeof roots !== 'object' && typeof roots !== 'function')) throw new TypeError(name + 'The provided value cannot be converted to a sequence.');
      for (root of roots) {
        if (!isShadowRoot(root)) throw new TypeError(name + "Failed to convert value to 'ShadowRoot'.");
        for (; isShadowRoot(root); root = ROOT(SHADOW_HOST(root))) SET_ADD(allowed, root);
      }
      return allowed;
    };
  })();

  // ---- document.caretPositionFromPoint(), caretRangeFromPoint() and CaretPosition (the boundary point nearest a point: the line under it, the fragment of the line, the unit boundary in it)
  if (typeof g.Document === 'function' && typeof g.DOMRect === 'function' && !g.Document.prototype.caretPositionFromPoint) (function () {
    var TOKEN = {};
    function CaretPosition(token = undefined, node, offset) {
      if (token !== TOKEN) throw new TypeError('Illegal constructor');
      hidden(this, '_node', node);
      hidden(this, '_offset', offset);
    }
    OBJECT_DEFINE_PROPERTY(CaretPosition.prototype, 'offsetNode', { get: function () { return this._node; }, configurable: true, enumerable: true });
    OBJECT_DEFINE_PROPERTY(CaretPosition.prototype, 'offset', { get: function () { return this._offset; }, configurable: true, enumerable: true });
    OBJECT_DEFINE_PROPERTY(CaretPosition.prototype, Symbol.toStringTag, { value: 'CaretPosition', configurable: true });
    def(CaretPosition.prototype, 'getClientRect', function getClientRect() {
      var range = document.createRange(), r, c = native.caretRect ? native.caretRect(this._node, this._offset) : null;
      if (c) return new g.DOMRect(c[0], c[1], c[3], c[2]);
      range.setStart(this._node, this._offset);
      range.collapse(true);
      r = range.getBoundingClientRect();
      return new g.DOMRect(r.x, r.y, 0, r.height);
    });
    def(g, 'CaretPosition', CaretPosition);
    function number(value, name) {
      var n = Number(value);
      if (!isFinite(n)) throw new TypeError("Failed to execute '" + name + "' on 'Document': The provided double value is non-finite.");
      return n;
    }
    // The boundary point [node, offset] nearest a point of the viewport, or null outside it; a point on no line is the start of the element there.
    function pointAt(doc, x, y, options) {
      var p, el, allowed = ALLOWED_ROOTS(options, "Failed to execute 'caretPositionFromPoint' on 'Document': ", 'CaretPositionFromPointOptions');
      if (!doc.defaultView || !doc.documentElement) return null;
      if (x < 0 || y < 0 || x >= doc.documentElement.clientWidth || y >= doc.documentElement.clientHeight) return null;
      p = native.positionAt ? native.positionAt(null, x, y) : null;
      if (p && p[0].nodeType === 3) return RETARGET_POINT(p[0], p[1], allowed, false);
      el = doc.elementFromPoint(x, y);
      // On a shape of a drawing, or a canvas, the point is the start of that element and not a place beside the drawing.
      if (p && !(el && (el.ownerSVGElement || el.localName === 'canvas'))) return RETARGET_POINT(p[0], p[1], allowed, false);
      return el ? RETARGET_POINT(el, 0, allowed, false) : null;
    }
    def(g.Document.prototype, 'caretPositionFromPoint', function caretPositionFromPoint(x, y, options = undefined) {
      var p;
      if (arguments.length < 2) throw new TypeError("Failed to execute 'caretPositionFromPoint' on 'Document': 2 arguments required, but only " + arguments.length + ' present.');
      p = pointAt(this, number(x, 'caretPositionFromPoint'), number(y, 'caretPositionFromPoint'), options);
      return p ? new CaretPosition(TOKEN, p[0], p[1]) : null;
    });
    def(g.Document.prototype, 'caretRangeFromPoint', function caretRangeFromPoint(x = undefined, y) {
      var p, range;
      if (arguments.length < 2) throw new TypeError("Failed to execute 'caretRangeFromPoint' on 'Document': 2 arguments required, but only " + arguments.length + ' present.');
      p = pointAt(this, number(x, 'caretRangeFromPoint'), number(y, 'caretRangeFromPoint'), null);
      if (!p) return null;
      range = this.createRange();
      range.setStart(p[0], p[1]);
      range.collapse(true);
      return range;
    });
  })();
