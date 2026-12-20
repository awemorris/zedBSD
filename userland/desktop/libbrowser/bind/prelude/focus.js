// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLOrSVGElement: tabIndex, nonce, autofocus, focus() and blur() of HTMLElement, SVGElement and MathMLElement.
  // The element a script focuses is document.activeElement and gets focus and blur events.
  (function () {
    var NS_HTML = 'http://www.w3.org/1999/xhtml', NS_SVG = 'http://www.w3.org/2000/svg', NS_XLINK = 'http://www.w3.org/1999/xlink';
    var focused = null;
    // The nonce slot: the value the IDL setter gave, until the content attribute changes (an observer of the element tells).
    var nonces = new WeakMap();
    var nonceObserver = typeof g.MutationObserver === 'function' ? new g.MutationObserver(forgetNonces) : null;
    function forgetNonces(records) {
      for (var i = 0; i < records.length; i++) nonces.delete(records[i].target);
    }
    function takeNonceRecords() {
      if (nonceObserver) forgetNonces(nonceObserver.takeRecords());
    }
    // The tabindex attribute by the rules for parsing integers, or null when it is absent, not a number or out of a long's range.
    function parsedTabIndex(el) {
      var v = el.getAttribute('tabindex'), m, n;
      if (v === null) return null;
      m = /^[\t\n\f\r ]*([+-]?)([0-9]+)/.exec(v);
      if (!m) return null;
      n = Number(m[2]);
      if (m[1] === '-') n = -n;
      if (n < -2147483648 || n > 2147483647) return null;
      return n | 0;
    }
    // A summary that is its parent details' first summary child.
    function isDetailsSummary(el) {
      var p = el.parentElement, c;
      if (!p || p.namespaceURI !== NS_HTML || p.localName !== 'details') return false;
      for (c = p.firstElementChild; c; c = c.nextElementSibling) {
        if (c.namespaceURI === NS_HTML && c.localName === 'summary') return c === el;
      }
      return false;
    }
    function defaultTabIndex(el) {
      var ns = el.namespaceURI, name = el.localName;
      if (ns === NS_HTML) {
        if (/^(a|area|button|frame|iframe|input|object|select|textarea)$/.test(name)) return 0;
        if (name === 'summary' && isDetailsSummary(el)) return 0;
      } else if (ns === NS_SVG && name === 'a') {
        return 0;
      }
      return -1;
    }
    // Whether focus() can focus an element: a tabindex that parses, or an element focusable by its kind.
    function canFocus(el) {
      var ns = el.namespaceURI, name = el.localName, type;
      if (parsedTabIndex(el) !== null) return true;
      if (ns === NS_HTML) {
        if (name === 'a' || name === 'area') return el.hasAttribute('href');
        if (name === 'button' || name === 'select' || name === 'textarea') return !el.hasAttribute('disabled');
        if (name === 'input') {
          type = el.getAttribute('type');
          return !el.hasAttribute('disabled') && (type === null || type.toLowerCase() !== 'hidden');
        }
        if (name === 'iframe') return true;
        if (name === 'summary' && isDetailsSummary(el)) return true;
        return el.isContentEditable === true;
      }
      if (ns === NS_SVG && name === 'a') return el.hasAttribute('href') || el.hasAttributeNS(NS_XLINK, 'href');
      return false;
    }
    function fire(el, type, related) {
      var ev;
      try { ev = new FocusEvent(type, { relatedTarget: related, bubbles: false }); } catch (e) { ev = new Event(type); }
      el.dispatchEvent(ev);
      try { el.dispatchEvent(new FocusEvent(type === 'focus' ? 'focusin' : 'focusout', { relatedTarget: related, bubbles: true })); } catch (e) { /* no FocusEvent */ }
    }
    function member(P, name, value) {
      Object.defineProperty(P, name, { value: value, writable: true, configurable: true, enumerable: true });
    }
    function accessor(P, name, get, set) {
      Object.defineProperty(P, name, { get: get, set: set, configurable: true, enumerable: true });
    }
    // Each including interface has its own functions, which take only its own elements.
    function install(C) {
      var P = C && C.prototype;
      if (!P || Object.prototype.hasOwnProperty.call(P, 'focus')) return;
      function check(el) {
        if (!(el instanceof C)) throw new TypeError('Illegal invocation');
      }
      accessor(P, 'tabIndex', function () {
        var n;
        check(this);
        n = parsedTabIndex(this);
        return n === null ? defaultTabIndex(this) : n;
      }, function (v) {
        check(this);
        this.setAttribute('tabindex', '' + (v | 0));
      });
      accessor(P, 'autofocus', function () {
        check(this);
        return this.hasAttribute('autofocus');
      }, function (v) {
        check(this);
        if (v) this.setAttribute('autofocus', ''); else this.removeAttribute('autofocus');
      });
      accessor(P, 'nonce', function () {
        var v;
        check(this);
        takeNonceRecords();
        if (nonces.has(this)) return nonces.get(this);
        v = this.getAttribute('nonce');
        return v === null ? '' : v;
      }, function (v) {
        check(this);
        v = '' + v;
        takeNonceRecords();
        nonces.set(this, v);
        if (nonceObserver) nonceObserver.observe(this, { attributes: true, attributeFilter: ['nonce'] });
      });
      member(P, 'focus', function focus() {
        var old = focused;
        check(this);
        if (!this.isConnected || !canFocus(this) || old === this) return;
        focused = this;
        if (old) fire(old, 'blur', this);
        fire(this, 'focus', old);
      });
      member(P, 'blur', function blur() {
        var old = focused;
        check(this);
        if (old !== this) return;
        focused = null;
        fire(old, 'blur', null);
      });
    }
    if (typeof document === 'undefined') return;
    install(g.HTMLElement);
    install(g.SVGElement);
    install(g.MathMLElement);
    if (!('activeElement' in document)) {
      Object.defineProperty(document, 'activeElement', { get: function () { return focused && focused.isConnected ? focused : document.body; }, configurable: true });
    }
    def(document, 'hasFocus', function hasFocus() { return true; });
  })();
