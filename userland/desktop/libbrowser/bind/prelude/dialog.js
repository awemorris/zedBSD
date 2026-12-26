// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Dialog: open, returnValue, show(), showModal() and close() (a modal dialog is in the top layer: a high z-index, fixed).
  // A dialog shown moves the focus into it (the page picks the element: native.focus with 4, the dialog's).
  if (typeof g.HTMLDialogElement === 'function') (function () {
    var P = g.HTMLDialogElement.prototype, ELEMENT_MATCHES = UNCURRY(g.Element.prototype.matches);
    var ELEMENT_HAS_ATTRIBUTE = UNCURRY(g.Element.prototype.hasAttribute), ELEMENT_REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var NODE_CONTAINS = UNCURRY(g.Node.prototype.contains);
    var HTML_FOCUS = g.HTMLElement && typeof g.HTMLElement.prototype.focus === 'function' ? UNCURRY(g.HTMLElement.prototype.focus) : null;
    var ACTIVE_DESC = g.Document ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'activeElement') : null;
    var ACTIVE_GET = ACTIVE_DESC && ACTIVE_DESC.get ? UNCURRY(ACTIVE_DESC.get) : null;
    var PREV_FOCUS = new SAFE_WEAK_MAP();
    function isOpen(d) { return ELEMENT_HAS_ATTRIBUTE(d, 'open'); }
    function modal(d) { return ELEMENT_MATCHES(d, ':modal'); }
    function activeEl() { return ACTIVE_GET ? ACTIVE_GET(document) : document.activeElement; }
    function saveFocus(d) {
      var prev = activeEl();
      if (prev && prev !== document.body && prev !== document.documentElement && prev !== d) WEAK_MAP_SET(PREV_FOCUS, d, prev);
      else WEAK_MAP_DELETE(PREV_FOCUS, d);
    }
    function canRestoreFocus(el) {
      var n, s;
      if (!el || !el.isConnected) return false;
      if (ELEMENT_HAS_ATTRIBUTE(el, 'disabled') || ELEMENT_HAS_ATTRIBUTE(el, 'inert')) return false;
      for (n = el; n && NODE_KIND(n) === 1; n = NODE_PARENT(n)) {
        if (ELEMENT_HAS_ATTRIBUTE(n, 'inert')) return false;
        s = GET_COMPUTED_STYLE(n);
        if (s.display === 'none') return false;
        if (n === el && s.visibility !== 'visible') return false;
      }
      return true;
    }
    OBJECT_DEFINE_PROPERTY(P, 'open', {
      __proto__: null,
      get: function () { return isOpen(this); },
      set: function (v) { if (v) { if (!isOpen(this)) this.setAttribute('open', ''); } else if (isOpen(this)) this.close(); },
      configurable: true, enumerable: true
    });
    OBJECT_DEFINE_PROPERTY(P, 'returnValue', {
      __proto__: null,
      get: function () { return this.__zedReturn === undefined ? '' : this.__zedReturn; },
      set: function (v) { hidden(this, '__zedReturn', String(v)); },
      configurable: true, enumerable: true
    });
    def(P, 'show', function show() {
      if (isOpen(this)) {
        if (modal(this)) throw new DOMException("Failed to execute 'show' on 'HTMLDialogElement': The dialog is open as a modal one: it has to be closed before it is shown without being modal.", 'InvalidStateError');
        return;
      }
      saveFocus(this);
      this.setAttribute('open', '');
      closePopovers(this);
      native.focus(this, 4);
    });
    def(P, 'showModal', function showModal() {
      if (ELEMENT_MATCHES(this, ':popover-open')) throw new DOMException("Failed to execute 'showModal' on 'HTMLDialogElement': The dialog is showing as a popover, and cannot be made modal while it is.", 'InvalidStateError');
      if (isOpen(this)) {
        if (modal(this)) return;
        throw new DOMException("Failed to execute 'showModal' on 'HTMLDialogElement': The dialog is open and not modal: it has to be closed before it is shown as a modal one.", 'InvalidStateError');
      }
      if (!this.isConnected) throw new DOMException("Failed to execute 'showModal' on 'HTMLDialogElement': The element is not in a document.", 'InvalidStateError');
      saveFocus(this);
      this.setAttribute('open', '');
      native.setPopover(this, true, true);
      closePopovers(this);
      native.focus(this, 4);
    });
    var closeDialog = function close(returnValue = undefined) {
      var d = this, prev, cur, inside;
      if (!isOpen(d)) return;
      prev = WEAK_MAP_GET(PREV_FOCUS, d);
      WEAK_MAP_DELETE(PREV_FOCUS, d);
      cur = activeEl();
      inside = !!(cur && (cur === d || NODE_CONTAINS(d, cur)));
      if (returnValue !== undefined) hidden(d, '__zedReturn', String(returnValue));
      ELEMENT_REMOVE_ATTRIBUTE(d, 'open');
      if (modal(d)) native.setPopover(d, false);
      if (prev && inside && canRestoreFocus(prev)) {
        if (HTML_FOCUS) HTML_FOCUS(prev, { __proto__: null, preventScroll: true });
        else native.focus(prev, 256);
      }
      SET_TIMEOUT(function () { EVENT_TARGET_DISPATCH(d, new SAFE_EVENT('close')); }, 0);
    };
    def(P, 'close', closeDialog);
    def(P, 'requestClose', function requestClose(returnValue = undefined) {
      var d = this, ev;
      if (!isOpen(d)) return;
      ev = new SAFE_EVENT('cancel', { __proto__: null, cancelable: true });
      if (!EVENT_TARGET_DISPATCH(d, ev)) return;
      if (!isOpen(d)) return;
      REFLECT_APPLY(closeDialog, d, returnValue !== undefined ? [returnValue] : []);
    });
    SUBMIT_DIALOG_CLOSE = UNCURRY(closeDialog);
  })();
