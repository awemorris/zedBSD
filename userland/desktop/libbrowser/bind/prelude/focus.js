// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  var HTMLElementPrototype = null;
  if (typeof document !== 'undefined') {
    // The interfaces are made when the first element is wrapped, so one is made here to find HTMLElement's prototype.
    HTMLElementPrototype = Object.getPrototypeOf(document.createElement('div'));
    while (HTMLElementPrototype && HTMLElementPrototype.constructor && HTMLElementPrototype.constructor.name !== 'HTMLElement')
      HTMLElementPrototype = Object.getPrototypeOf(HTMLElementPrototype);
  }
  if (HTMLElementPrototype && HTMLElementPrototype.constructor && !HTMLElementPrototype.focus) {
    // Focus (ws074-p232): the element a script focuses is document.activeElement and gets focus and blur events.
    var focused = null;
    var focusable = /^(a|area|button|input|select|textarea|iframe|summary)$/i;
    var fire = function (el, type, related) {
      var ev;
      try { ev = new FocusEvent(type, { relatedTarget: related, bubbles: false }); } catch (e) { ev = new Event(type); }
      el.dispatchEvent(ev);
      try { el.dispatchEvent(new FocusEvent(type === 'focus' ? 'focusin' : 'focusout', { relatedTarget: related, bubbles: true })); } catch (e) { /* no FocusEvent */ }
    };
    var canFocus = function (el) {
      return focusable.test(el.tagName) || el.hasAttribute('tabindex') || el.isContentEditable === true;
    };
    def(HTMLElementPrototype, 'focus', function focus() {
      var old = focused;
      if (!this.isConnected || !canFocus(this) || old === this) return;
      focused = this;
      if (old) fire(old, 'blur', this);
      fire(this, 'focus', old);
    });
    def(HTMLElementPrototype, 'blur', function blur() {
      var old = focused;
      if (old !== this) return;
      focused = null;
      fire(old, 'blur', null);
    });
    if (!('activeElement' in document)) {
      Object.defineProperty(document, 'activeElement', { get: function () { return focused && focused.isConnected ? focused : document.body; }, configurable: true });
    }
    def(document, 'hasFocus', function hasFocus() { return true; });
  } else if (typeof document !== 'undefined' && !('activeElement' in document)) {
    Object.defineProperty(document, 'activeElement', { get: function () { return document.body; }, configurable: true });
    def(document, 'hasFocus', function hasFocus() { return true; });
  }
