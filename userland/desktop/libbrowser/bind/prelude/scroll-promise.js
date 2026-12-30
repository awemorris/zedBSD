// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The scrolls a script asks for (scrollTo, scroll, scrollBy of the window and of an element, and scrollIntoView) return a promise
  // (CSSOM View): fulfilled when the scroll is done, that is by the next frame, or for a smooth one that moved after its scrollend.  What
  // a call throws rejects the promise.
  (function () {
    if (typeof g.requestAnimationFrame !== 'function' || !g.document) return;
    var FRAME = g.requestAnimationFrame, NODE_OWNER = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'ownerDocument').get);
    var CAPTURE = { __proto__: null, capture: true, passive: true };
    var EVENT_TARGET = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Event.prototype, 'target').get);
    // Fulfills by the next frame, or once a smooth scroll ends in a document (of the scroller, or of any when none is given): one that
    // moves has its first scroll event with the first or second frame.
    function settle(doc, scroller, smooth, resolve) {
      var moved = false, frames = 0;
      function ended(e) { if (!scroller || EVENT_TARGET(e) === scroller) done(); }
      function done() {
        if (smooth) { EVENT_TARGET_REMOVE(doc, 'scroll', began, CAPTURE); EVENT_TARGET_REMOVE(doc, 'scrollend', ended, CAPTURE); }
        resolve({ interrupted: false });
      }
      function began(e) { if (!scroller || EVENT_TARGET(e) === scroller) moved = true; }
      function frame() {
        frames++;
        if (!smooth || (frames > 2 && !moved)) done();
        else if (!moved) REFLECT_APPLY(FRAME, g, [frame]);
      }
      if (smooth) { EVENT_TARGET_ADD(doc, 'scroll', began, CAPTURE); EVENT_TARGET_ADD(doc, 'scrollend', ended, CAPTURE); }
      REFLECT_APPLY(FRAME, g, [frame]);
    }
    // Puts a function that returns the promise in the place of a native one of the same name.
    function wrap(o, name, owner, places) {
      var native = o[name];
      if (typeof native !== 'function') return;
      def(o, name, { [name]() {
        var self = this, args = arguments, option = args[0];
        return new SAFE_PROMISE(function (resolve) {
          var smooth, doc, kind = typeof option;
          if (places && args.length === 1 && option !== undefined && option !== null && kind !== 'object' && kind !== 'function')
            throw new SAFE_TYPE_ERROR("Failed to execute '" + name + "' on '" + owner + "': The provided value is not of type 'ScrollToOptions'.");
          REFLECT_APPLY(native, self, args);
          smooth = args.length === 1 && option !== null && kind === 'object' && option.behavior === 'smooth';
          doc = owner === 'Window' ? g.document : NODE_OWNER(self);
          settle(doc, places ? (owner === 'Window' || self === doc.scrollingElement ? doc : self) : null, smooth, resolve);
        });
      } }[name]);
    }
    ['scrollTo', 'scroll', 'scrollBy'].forEach(function (name) { wrap(g, name, 'Window', true); wrap(g.Element.prototype, name, 'Element', true); });
    wrap(g.Element.prototype, 'scrollIntoView', 'Element', false);
  })();
