// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Popover: the popover attribute and showPopover(), hidePopover(), togglePopover() (the top layer is a high z-index).
  // A popover shown moves the focus to its autofocus element (the page picks it: native.focus with 5, the popover's).
  // closePopovers(element) closes the auto and hint popovers element is not in, as what goes over them does (a dialog or a fullscreen element shown).
  var closePopovers = function (element) { };
  if (typeof g.HTMLElement === 'function' && typeof g.ShadowRoot === 'function' && !g.HTMLElement.prototype.showPopover) (function () {
    function kind(element) {
      var v = element.getAttribute('popover');
      if (v === null) return null;
      v = v.toLowerCase();
      if (v === '' || v === 'auto') return 'auto';
      return v === 'hint' ? 'hint' : 'manual';
    }
    var NODE_CONTAINS = UNCURRY(g.Node.prototype.contains), NODE_ROOT = UNCURRY(g.Node.prototype.getRootNode);
    var ELEMENT_MATCHES = UNCURRY(g.Element.prototype.matches), ARRAY_SPLICE = UNCURRY(Array.prototype.splice);
    var SHADOW_HOST = UNCURRY(Object.getOwnPropertyDescriptor(g.ShadowRoot.prototype, 'host').get), ARRAY_INDEX_OF = UNCURRY(Array.prototype.indexOf);
    var listed = [];     // the auto and hint popovers shown, in the order they were (one that left the document may be in it still)
    function open(element) { return ELEMENT_MATCHES(element, ':popover-open'); }
    function need(element) {
      if (kind(element) === null) throw new DOMException('The element has no popover attribute.', 'NotSupportedError');
    }
    // The ToggleEvent of a popover's change; a plain Event with the two states when the page has put something else in its name.
    function toggleEvent(type, init) {
      var ev;
      try {
        ev = new g.ToggleEvent(type, init);
        if (ev instanceof SAFE_EVENT) return ev;
      } catch (e) { }
      ev = new SAFE_EVENT(type, init);
      ev.oldState = init.oldState;
      ev.newState = init.newState;
      return ev;
    }
    function toggled(element, from, to) {
      QUEUE_MICROTASK(function () {
        EVENT_TARGET_DISPATCH(element, toggleEvent('toggle', { __proto__: null, oldState: from, newState: to }));
      });
    }
    function close(element) {
      if (!open(element)) return;
      EVENT_TARGET_DISPATCH(element, toggleEvent('beforetoggle', { __proto__: null, oldState: 'open', newState: 'closed' }));
      if (!open(element)) return;
      unlist(element);
      native.setPopover(element, false);
      toggled(element, 'open', 'closed');
    }
    function unlist(element) {
      var index;
      for (index = listed.length - 1; index >= 0; index--)
        if (listed[index] === element || !open(listed[index])) ARRAY_SPLICE(listed, index, 1);
    }
    // The host of a shadow root, or null for what is none (a document, or the top of a tree taken out of one).  Only the browser's
    // own getter is asked: a page may give any of those a host of its own.
    function hostOf(root) { try { return SHADOW_HOST(root); } catch (e) { return null; } }
    // Whether element is popover, or in it (through the hosts of the shadow trees it is in).
    function within(popover, element) {
      for (; element; element = hostOf(NODE_ROOT(element)))
        if (NODE_CONTAINS(popover, element)) return true;
      return false;
    }
    // Closes those of the popovers listed above the last one stop accepts that wanted accepts, the last first.
    function closeAbove(stop, wanted) {
      var closing = [], index;
      unlist(null);
      for (index = listed.length - 1; index >= 0 && !stop(listed[index]); index--)
        if (wanted(listed[index])) closing[closing.length] = listed[index];
      for (index = 0; index < closing.length; index++) close(closing[index]);
    }
    closePopovers = function (element) { closeAbove(function (popover) { return within(popover, element); }, function () { return true; }); };
    OBJECT_DEFINE_PROPERTY(g.HTMLElement.prototype, 'popover', {
      __proto__: null,
      get: function () { return kind(this); },
      set: function (v) { if (v === null) this.removeAttribute('popover'); else this.setAttribute('popover', String(v)); },
      configurable: true, enumerable: true
    });
    def(g.HTMLElement.prototype, 'showPopover', function showPopover() {
      var element = this, type = kind(this);
      need(this);
      if (open(this)) return;
      if (!this.isConnected) throw new DOMException('The element is not connected.', 'InvalidStateError');
      if (this.matches(':fullscreen')) throw new DOMException('Invalid on fullscreen elements.', 'InvalidStateError');
      if (!EVENT_TARGET_DISPATCH(this, toggleEvent('beforetoggle', { __proto__: null, oldState: 'closed', newState: 'open', cancelable: true }))) return;
      if (type === 'auto') closePopovers(this);
      if (type === 'hint') closeAbove(function (popover) { return within(popover, element); }, function (popover) { return kind(popover) === 'hint'; });
      // The listeners of those events may have opened it, or taken it away.
      if (open(this) || !this.isConnected || kind(this) !== type) return;
      native.setPopover(this, true);
      unlist(this);
      if (type !== 'manual') listed[listed.length] = this;
      toggled(this, 'closed', 'open');
      native.focus(this, 5);
    });
    def(g.HTMLElement.prototype, 'hidePopover', function hidePopover() {
      need(this);
      var element = this;
      if (!open(this)) return;
      // The auto popovers shown after it, and the hints in it, close first.
      if (kind(this) === 'auto' && ARRAY_INDEX_OF(listed, element) >= 0)
        closeAbove(function (popover) { return popover === element; }, function (popover) { return kind(popover) === 'auto' || within(element, popover); });
      close(this);
    });
    def(g.HTMLElement.prototype, 'togglePopover', function togglePopover(force) {
      need(this);
      var want = force === undefined ? !open(this) : !!force;
      if (want) this.showPopover(); else this.hidePopover();
      return open(this);
    });
  })();
