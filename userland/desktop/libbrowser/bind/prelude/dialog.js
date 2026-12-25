// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Dialog: open, returnValue, show(), showModal() and close() (a modal dialog is in the top layer: a high z-index, fixed).
  // A dialog shown moves the focus into it (the page picks the element: native.focus with 4, the dialog's).
  if (typeof g.HTMLDialogElement === 'function') (function () {
    var P = g.HTMLDialogElement.prototype, ELEMENT_MATCHES = UNCURRY(g.Element.prototype.matches);
    var ELEMENT_HAS_ATTRIBUTE = UNCURRY(g.Element.prototype.hasAttribute), ELEMENT_REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    function isOpen(d) { return ELEMENT_HAS_ATTRIBUTE(d, 'open'); }
    function modal(d) { return ELEMENT_MATCHES(d, ':modal'); }
    OBJECT_DEFINE_PROPERTY(P, 'open', {
      get: function () { return isOpen(this); },
      set: function (v) { if (v) { if (!isOpen(this)) this.setAttribute('open', ''); } else if (isOpen(this)) this.close(); },
      configurable: true, enumerable: true
    });
    OBJECT_DEFINE_PROPERTY(P, 'returnValue', {
      get: function () { return this.__zedReturn === undefined ? '' : this.__zedReturn; },
      set: function (v) { hidden(this, '__zedReturn', String(v)); },
      configurable: true, enumerable: true
    });
    def(P, 'show', function show() {
      if (isOpen(this)) {
        if (modal(this)) throw new DOMException("Failed to execute 'show' on 'HTMLDialogElement': The dialog is open as a modal one: it has to be closed before it is shown without being modal.", 'InvalidStateError');
        return;
      }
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
      this.setAttribute('open', '');
      native.setPopover(this, true, true);
      closePopovers(this);
      native.focus(this, 4);
    });
    var closeDialog = function close(returnValue = undefined) {
      var d = this;
      if (!isOpen(d)) return;
      if (returnValue !== undefined) hidden(d, '__zedReturn', String(returnValue));
      ELEMENT_REMOVE_ATTRIBUTE(d, 'open');
      if (modal(d)) native.setPopover(d, false);
      SET_TIMEOUT(function () { EVENT_TARGET_DISPATCH(d, new SAFE_EVENT('close')); }, 0);
    };
    def(P, 'close', closeDialog);
    SUBMIT_DIALOG_CLOSE = UNCURRY(closeDialog);
  })();
