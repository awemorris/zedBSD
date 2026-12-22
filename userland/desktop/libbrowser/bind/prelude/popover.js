// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Popover: the popover attribute and showPopover(), hidePopover(), togglePopover() (the top layer is a high z-index).
  // A popover shown moves the focus to its autofocus element (the page picks it: native.focus with 5, the popover's).
  if (typeof g.Element === 'function' && !g.Element.prototype.showPopover) (function () {
    function kind(element) {
      var v = element.getAttribute('popover');
      if (v === null) return null;
      v = v.toLowerCase();
      if (v === '' || v === 'auto') return 'auto';
      return v === 'hint' ? 'hint' : 'manual';
    }
    function open(element) { return element.matches(':popover-open'); }
    function need(element) {
      if (kind(element) === null) throw new DOMException('The element has no popover attribute.', 'NotSupportedError');
    }
    function change(element, to) {
      var from = to === 'open' ? 'closed' : 'open', ev;
      if (typeof g.ToggleEvent === 'function') ev = new g.ToggleEvent('beforetoggle', { __proto__: null, oldState: from, newState: to, cancelable: to === 'open' });
      else { ev = new SAFE_EVENT('beforetoggle', { __proto__: null, cancelable: to === 'open' }); ev.oldState = from; ev.newState = to; }
      if (!EVENT_TARGET_DISPATCH(element, ev) && to === 'open') return false;
      native.setPopover(element, to === 'open');
      QUEUE_MICROTASK(function () {
        var t;
        if (typeof g.ToggleEvent === 'function') t = new g.ToggleEvent('toggle', { __proto__: null, oldState: from, newState: to });
        else { t = new SAFE_EVENT('toggle'); t.oldState = from; t.newState = to; }
        EVENT_TARGET_DISPATCH(element, t);
      });
      return true;
    }
    OBJECT_DEFINE_PROPERTY(g.Element.prototype, 'popover', {
      get: function () { return kind(this); },
      set: function (v) { if (v === null) this.removeAttribute('popover'); else this.setAttribute('popover', String(v)); },
      configurable: true, enumerable: true
    });
    def(g.Element.prototype, 'showPopover', function showPopover() {
      need(this);
      if (open(this)) return;
      if (!this.isConnected) throw new DOMException('The element is not connected.', 'InvalidStateError');
      if (kind(this) === 'auto') {
        Array.from(document.querySelectorAll('[popover]:popover-open')).forEach(function (other) {
          if (other !== this && kind(other) === 'auto' && !other.contains(this) && !this.contains(other)) change(other, 'closed');
        }, this);
      }
      if (change(this, 'open')) native.focus(this, 5);
    });
    def(g.Element.prototype, 'hidePopover', function hidePopover() {
      need(this);
      if (!open(this)) return;
      change(this, 'closed');
    });
    def(g.Element.prototype, 'togglePopover', function togglePopover(force) {
      need(this);
      var want = force === undefined ? !open(this) : !!force;
      if (want) this.showPopover(); else this.hidePopover();
      return open(this);
    });
  })();
