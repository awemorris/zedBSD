// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Dialog: open, returnValue, show(), showModal() and close() (a modal dialog is in the top layer: a high z-index, fixed).
  // A dialog shown moves the focus into it (the page picks the element: native.focus with 4, the dialog's).
  if (typeof g.HTMLDialogElement === 'function') (function () {
    var P = g.HTMLDialogElement.prototype, ELEMENT_MATCHES = UNCURRY(g.Element.prototype.matches);
    var ELEMENT_HAS_ATTRIBUTE = UNCURRY(g.Element.prototype.hasAttribute), ELEMENT_REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var HTML_FOCUS = g.HTMLElement && typeof g.HTMLElement.prototype.focus === 'function' ? UNCURRY(g.HTMLElement.prototype.focus) : null;
    var ACTIVE_DESC = g.Document ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'activeElement') : null;
    var ACTIVE_GET = ACTIVE_DESC && ACTIVE_DESC.get ? UNCURRY(ACTIVE_DESC.get) : null;
    var PREV_FOCUS = new SAFE_WEAK_MAP();
    var ELEMENT_GET_ATTRIBUTE = UNCURRY(g.Element.prototype.getAttribute), BOX_OF = UNCURRY(g.Element.prototype.getBoundingClientRect);
    var DOCUMENT_QUERY_ALL = UNCURRY(g.Document.prototype.querySelectorAll);
    var DIALOG_SPLICE = UNCURRY(Array.prototype.splice);
    var CLOSE_OF = new SAFE_WEAK_MAP();        // the close watcher of a dialog shown
    var REQUESTED = new SAFE_WEAK_MAP();       // { value } while requestClose() asks, which closedby does not stop
    var pressedDialog = null;                  // what the pointerdown under way was on, for light dismiss
    function isOpen(d) { return ELEMENT_HAS_ATTRIBUTE(d, 'open'); }
    function modal(d) { return ELEMENT_MATCHES(d, ':modal'); }
    // What may close a dialog: "any" (a close request or a press outside), "closerequest" (a close request) or "none".
    function closedBy(d) {
      var value = ELEMENT_GET_ATTRIBUTE(d, 'closedby');
      if (value !== null) {
        value = STRING_TO_LOWER_CASE(value);
        if (value === 'any' || value === 'closerequest' || value === 'none') return value;
      }
      return modal(d) ? 'closerequest' : 'none';
    }
    // Drops the dialogs that are not shown any more (closed or taken out without close()).
    function prune() {
      var i;
      for (i = closeDialogs.length - 1; i >= 0; i--)
        if (!isOpen(closeDialogs[i]) || !closeDialogs[i].isConnected) DIALOG_SPLICE(closeDialogs, i, 1);
    }
    function unwatch(d) {
      var watcher = WEAK_MAP_GET(CLOSE_OF, d), i;
      if (watcher) {
        WEAK_MAP_DELETE(CLOSE_OF, d);
        closeDestroy(watcher);
      }
      for (i = closeDialogs.length - 1; i >= 0; i--)
        if (closeDialogs[i] === d) DIALOG_SPLICE(closeDialogs, i, 1);
      closeSync();
    }
    // A dialog shown is one a close request closes, unless closedby says not: cancel is fired at it first.
    function watch(d) {
      unwatch(d);
      prune();
      closeDialogs[closeDialogs.length] = d;
      WEAK_MAP_SET(CLOSE_OF, d, closeWatch(function (cancelable) {
        return native.fire(d, new SAFE_EVENT('cancel', { __proto__: null, cancelable: cancelable }), 'cancel');
      }, function () {
        var requested = WEAK_MAP_GET(REQUESTED, d);
        closeFrom(d, requested ? requested.value : undefined, requested ? requested.source : null);
      }, function () { return !!WEAK_MAP_GET(REQUESTED, d) || closedBy(d) !== 'none'; }, function () { return isOpen(d) && d.isConnected; }));
    }
    closeAdopt = function () {
      var shown = DOCUMENT_QUERY_ALL(document, 'dialog[open][closedby]'), i;
      for (i = 0; i < shown.length; i++)
        if (!WEAK_MAP_GET(CLOSE_OF, shown[i])) watch(shown[i]);
    };
    // The dialog a press at x, y on node is in, or null (a press on a modal dialog's backdrop is in none).
    function dialogAt(node, x, y) {
      var box;
      if (NODE_KIND(node) === 1 && ELEMENT_MATCHES(node, 'dialog') && isOpen(node) && modal(node)) {
        box = BOX_OF(node);
        if (x < box.left || x >= box.right || y < box.top || y >= box.bottom) return null;
      }
      for (; node; node = closeFlatParent(node))
        if (NODE_KIND(node) === 1 && ELEMENT_MATCHES(node, 'dialog') && isOpen(node)) return node;
      return null;
    }
    // A press and a release outside the last dialog shown, closedby any, ask it to close.
    lightDismissDialog = function (up, target, x, y) {
      var at, pressed, top, watcher;
      prune();
      closeSync();
      at = closeDialogs.length ? dialogAt(target, x, y) : null;
      if (!up) {
        pressedDialog = at;
        return;
      }
      pressed = pressedDialog;
      pressedDialog = null;
      if (!closeDialogs.length || at !== pressed) return;
      top = closeDialogs[closeDialogs.length - 1];
      if (at === top || closedBy(top) !== 'any') return;
      watcher = WEAK_MAP_GET(CLOSE_OF, top);
      if (watcher) closeRequest(watcher, false);
    };
    // What has the focus, itself when it is in a shadow tree (null or the body: nothing).
    function activeEl() {
      var at = native.focused(true);
      if (at !== undefined) return at;
      if (ACTIVE_GET) return ACTIVE_GET(document);
      return document.activeElement;
    }
    // Whether a node is a dialog or in it, in the flat tree (a shadow tree in it, what its slots show).
    function inDialog(d, node) {
      for (; node; node = closeFlatParent(node))
        if (node === d) return true;
      return false;
    }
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
      set: function (v) { if (v) { if (!isOpen(this)) { this.setAttribute('open', ''); if (this.isConnected) watch(this); } } else if (isOpen(this)) this.close(); },
      configurable: true, enumerable: true
    });
    OBJECT_DEFINE_PROPERTY(P, 'returnValue', {
      __proto__: null,
      get: function () { return this.__zedReturn === undefined ? '' : this.__zedReturn; },
      set: function (v) { hidden(this, '__zedReturn', String(v)); },
      configurable: true, enumerable: true
    });
    // Fires beforetoggle at a dialog about to open (which may be canceled) or to close; false when it was canceled.
    function beforeToggle(d, from, to, source) {
      return fireOwn(d, toggleEvent('beforetoggle', { __proto__: null, oldState: from, newState: to, source: source, cancelable: to === 'open' }), 'beforetoggle');
    }
    def(P, 'show', function show() {
      if (isOpen(this)) {
        if (modal(this)) throw new DOMException("Failed to execute 'show' on 'HTMLDialogElement': The dialog is open as a modal one: it has to be closed before it is shown without being modal.", 'InvalidStateError');
        return;
      }
      if (!beforeToggle(this, 'closed', 'open', null) || isOpen(this)) return;
      toggled(this, 'closed', 'open', null);
      saveFocus(this);
      this.setAttribute('open', '');
      closePopovers(this);
      watch(this);
      native.focus(this, 4);
    });
    // showModal(), from a button's command when source is that button.
    function showModalFrom(d, source) {
      if (ELEMENT_MATCHES(d, ':popover-open')) throw new DOMException("Failed to execute 'showModal' on 'HTMLDialogElement': The dialog is showing as a popover, and cannot be made modal while it is.", 'InvalidStateError');
      if (isOpen(d)) {
        if (modal(d)) return;
        throw new DOMException("Failed to execute 'showModal' on 'HTMLDialogElement': The dialog is open and not modal: it has to be closed before it is shown as a modal one.", 'InvalidStateError');
      }
      if (!d.isConnected) throw new DOMException("Failed to execute 'showModal' on 'HTMLDialogElement': The element is not in a document.", 'InvalidStateError');
      if (!beforeToggle(d, 'closed', 'open', source)) return;
      // The listener may have opened it, taken it out or made it a popover shown.
      if (isOpen(d) || !d.isConnected || ELEMENT_MATCHES(d, ':popover-open')) return;
      toggled(d, 'closed', 'open', source);
      saveFocus(d);
      d.setAttribute('open', '');
      native.setPopover(d, true, true);
      closePopovers(d);
      watch(d);
      native.focus(d, 4);
    }
    def(P, 'showModal', function showModal() { showModalFrom(this, null); });
    // close(), from a button's command when source is that button.
    function closeFrom(d, returnValue, source) {
      var prev, wasModal, returns;
      if (!isOpen(d)) return;
      beforeToggle(d, 'open', 'closed', source);
      if (!isOpen(d)) return;
      toggled(d, 'open', 'closed', source);
      prev = WEAK_MAP_GET(PREV_FOCUS, d);
      WEAK_MAP_DELETE(PREV_FOCUS, d);
      // The focus goes back from a modal dialog wherever it is, from any other only when it is in the dialog.
      wasModal = modal(d);
      returns = wasModal || inDialog(d, activeEl());
      if (returnValue !== undefined) hidden(d, '__zedReturn', String(returnValue));
      ELEMENT_REMOVE_ATTRIBUTE(d, 'open');
      if (wasModal) native.setPopover(d, false);
      unwatch(d);
      if (prev && returns && canRestoreFocus(prev)) {
        if (HTML_FOCUS) HTML_FOCUS(prev, { __proto__: null, preventScroll: true });
        else native.focus(prev, 256);
      }
      SET_TIMEOUT(function () { native.fire(d, new SAFE_EVENT('close'), 'close'); }, 0);
    }
    var closeDialog = function close(returnValue = undefined) { closeFrom(this, returnValue, null); };
    def(P, 'close', closeDialog);
    // requestClose(), from a button's command when source is that button.
    function requestCloseFrom(d, returnValue, source) {
      var ev, watcher = WEAK_MAP_GET(CLOSE_OF, d);
      if (!isOpen(d)) return;
      if (watcher && watcher.active) {
        // Asked as a close request is, but closedby does not stop it.
        WEAK_MAP_SET(REQUESTED, d, { __proto__: null, value: returnValue, source: source });
        try {
          closeRequest(watcher, false);
        } finally {
          WEAK_MAP_DELETE(REQUESTED, d);
        }
        return;
      }
      ev = new SAFE_EVENT('cancel', { __proto__: null, cancelable: true });
      if (!native.fire(d, ev, 'cancel')) return;
      closeFrom(d, returnValue, source);
    }
    def(P, 'requestClose', function requestClose(returnValue = undefined) { requestCloseFrom(this, returnValue, null); });
    dialogCommand = function (d, command, source, value) {
      if (command === 'show-modal') {
        if (!isOpen(d)) showModalFrom(d, source);
      } else if (command === 'close') {
        closeFrom(d, value, source);
      } else {
        requestCloseFrom(d, value, source);
      }
    };
    OBJECT_DEFINE_PROPERTY(P, 'closedBy', {
      __proto__: null,
      get: function () { return closedBy(this); },
      set: function (v) { this.setAttribute('closedby', SAFE_STRING(v)); },
      configurable: true, enumerable: true
    });
    SUBMIT_DIALOG_CLOSE = UNCURRY(closeDialog);
  })();
