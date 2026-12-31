// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Editing: the contenteditable states, and which HTML elements are editable or editing hosts (the parts after this one use them too).
  var EDIT_NS_HTML = 'http://www.w3.org/1999/xhtml';
  // The namespace of an element of any window, which tells the interface it has (HTMLElement, SVGElement or MathMLElement) where an
  // instanceof knows only this window's; it throws Illegal invocation for what is no element.
  var ELEMENT_NAMESPACE = g.Element ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'namespaceURI').get) : null;
  // Its local name, whatever property a page put on the element itself.
  var ELEMENT_LOCAL_NAME = g.Element ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'localName').get) : null;
  // A node's parent and type, and an element's attribute, whatever a form puts on itself: a control of a form is a property
  // of the form under its name, and would hide these (and lead a walk up the tree round in a circle).
  var NODE_PARENT = g.Node ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'parentNode').get) : null;
  var NODE_KIND = g.Node ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'nodeType').get) : null;
  var ELEMENT_ATTRIBUTE = g.Element ? UNCURRY(g.Element.prototype.getAttribute) : null;
  var DESIGN_MODE = g.Document ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'designMode').get) : null;
  // The state of the contenteditable attribute: 'true' (also the empty value), 'false', 'plaintext-only', or 'inherit'
  // (absent or any other value).  The keywords are matched in ASCII case-insensitively.
  function editableState(el) {
    var v = ELEMENT_ATTRIBUTE(el, 'contenteditable');
    if (v === null) return 'inherit';
    v = asciiLower(v);
    if (v === '' || v === 'true') return 'true';
    if (v === 'false' || v === 'plaintext-only') return v;
    return 'inherit';
  }
  function asciiLower(v) {
    return v.replace(/[A-Z]/g, function (c) { return String.fromCharCode(c.charCodeAt(0) + 32); });
  }
  // Whether an HTML element is editable or an editing host: the nearest of it and its ancestors with a state of its own
  // decides, and the walk ends (not editable) at a parent that is not an HTML element (an SVG or MathML element, a
  // shadow root, a fragment or the document, which is editable as a whole in designMode).
  function isEditable(el) {
    var e, state;
    for (e = el; e && NODE_KIND(e) === 1 && ELEMENT_NAMESPACE(e) === EDIT_NS_HTML; e = NODE_PARENT(e)) {
      state = editableState(e);
      if (state === 'true' || state === 'plaintext-only') return true;
      if (state === 'false') return false;
    }
    return !!e && NODE_KIND(e) === 9 && DESIGN_MODE(e) === 'on';
  }
  // An editing host that focus() takes: an HTML element that is made editable by its own attribute, inside no editable
  // HTML parent (a host nested in an editable region is part of it, as in Chromium).  In designMode it is the document's body.
  function isEditingHost(el) {
    var state = editableState(el), p = NODE_PARENT(el), top = p && NODE_PARENT(p);
    if (top && NODE_KIND(top) === 9 && DESIGN_MODE(top) === 'on') return state !== 'false' && ELEMENT_LOCAL_NAME(el) === 'body';
    if (state !== 'true' && state !== 'plaintext-only') return false;
    return !(p && NODE_KIND(p) === 1 && ELEMENT_NAMESPACE(p) === EDIT_NS_HTML && isEditable(p));
  }

  // ---- HTMLOrSVGElement: tabIndex, nonce, autofocus, focus() and blur() of HTMLElement, SVGElement and MathMLElement.
  // The page keeps the focus of its document (native.focus and native.focused): the keys, Tab, a press and focus() move
  // the same one.  A window whose page keeps none (a frame's) keeps it here, as focused.
  (function () {
    var NS_HTML = 'http://www.w3.org/1999/xhtml', NS_SVG = 'http://www.w3.org/2000/svg', NS_XLINK = 'http://www.w3.org/1999/xlink';
    var focused = null;
    // The nonce slot: the value the IDL setter gave, until the content attribute changes (an observer of the element tells).
    var nonces = new WeakMap();
    var nonceObserver = typeof g.MutationObserver === 'function' ? new g.MutationObserver(forgetNonces) : null;
    function forgetNonces(records) {
      for (var i = 0; i < records.length; i++) WEAK_MAP_DELETE(nonces, MUTATION_RECORD_TARGET(records[i]));
    }
    function takeNonceRecords() {
      if (nonceObserver) forgetNonces(MUTATION_OBSERVER_TAKE_RECORDS(nonceObserver));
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
        if ((name === 'audio' || name === 'video') && el.hasAttribute('controls')) return 0;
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
        if ((name === 'audio' || name === 'video') && el.hasAttribute('controls')) return true;
        if (name === 'iframe') return true;
        if (name === 'summary' && isDetailsSummary(el)) return true;
        if (name === 'dialog') return el.hasAttribute('open');
        return isEditingHost(el);
      }
      if (ns === NS_SVG && name === 'a') return el.hasAttribute('href') || el.hasAttributeNS(NS_XLINK, 'href');
      return false;
    }
    function fire(el, type, related) {
      var ev;
      try { ev = new FocusEvent(type, { __proto__: null, relatedTarget: related, bubbles: false }); } catch (e) { ev = new SAFE_EVENT(type); }
      EVENT_TARGET_DISPATCH(el, ev);
      try { EVENT_TARGET_DISPATCH(el, new FocusEvent(type === 'focus' ? 'focusin' : 'focusout', { __proto__: null, relatedTarget: related, bubbles: true })); } catch (e) { /* no FocusEvent */ }
    }
    function member(P, name, value) {
      OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, value: value, writable: true, configurable: true, enumerable: true });
    }
    function accessor(P, name, get, set) {
      OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, get: get, set: set, configurable: true, enumerable: true });
    }
    // Each including interface has its own functions, which take only its own elements (those of its namespace, whichever window made them).
    function install(C, ns) {
      var P = C && C.prototype;
      if (!P || OBJECT_HAS_OWN(P, 'focus')) return;
      function check(el) {
        if (ELEMENT_NAMESPACE(el) !== ns) throw new TypeError('Illegal invocation');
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
        if (nonceObserver) MUTATION_OBSERVER_OBSERVE(nonceObserver, this, { attributes: true, attributeFilter: ['nonce'] });
      });
      member(P, 'focus', function focus() {
        var old = focused, options = arguments[0], how = 1, visible;
        check(this);
        // FocusOptions: focusVisible decides the ring and preventScroll keeps the scroll (else the page brings the element into view).
        if (options !== undefined && options !== null) {
          if (typeof options !== 'object' && typeof options !== 'function')
            throw new TypeError("Failed to execute 'focus' on '" + C.name + "': The provided value is not of type 'FocusOptions'.");
          visible = options.focusVisible;
          if (visible !== undefined) how = visible ? 2 : 3;
          if (options.preventScroll) how |= 256;
        }
        if (native.focus(this, how)) return;
        if (!this.isConnected || !canFocus(this) || old === this) return;
        focused = this;
        if (old) fire(old, 'blur', this);
        fire(this, 'focus', old);
      });
      member(P, 'blur', function blur() {
        var old = focused;
        check(this);
        if (native.focus(this, 0)) return;
        if (old !== this) return;
        focused = null;
        fire(old, 'blur', null);
      });
    }
    // HTMLElement's contentEditable (the enumerated attribute) and isContentEditable.
    function installEditable(C, ns) {
      var P = C && C.prototype;
      if (!P || OBJECT_HAS_OWN(P, 'contentEditable')) return;
      function check(el) {
        if (ELEMENT_NAMESPACE(el) !== ns) throw new TypeError('Illegal invocation');
      }
      accessor(P, 'contentEditable', function () {
        check(this);
        return editableState(this);
      }, function (v) {
        var key;
        check(this);
        v = '' + v;
        key = asciiLower(v);
        if (key === 'inherit') this.removeAttribute('contenteditable');
        else if (key === 'true' || key === 'false' || key === 'plaintext-only') this.setAttribute('contenteditable', key);
        else throw new DOMException("Failed to set the 'contentEditable' property on 'HTMLElement': The value provided ('" + v +
          "') is not one of 'true', 'false', 'plaintext-only', or 'inherit'.", 'SyntaxError');
      });
      accessor(P, 'isContentEditable', function () {
        check(this);
        return isEditable(this);
      }, undefined);
    }
    // The nonce a script gave an element through its nonce property, for the content security policy's check of the script (null when it gave none).
    native.setNonceReader(function (el) {
      var v;
      takeNonceRecords();
      v = WEAK_MAP_GET(nonces, el);
      return typeof v === 'string' ? v : null;
    });
    if (typeof document === 'undefined') return;
    install(g.HTMLElement, NS_HTML);
    installEditable(g.HTMLElement, NS_HTML);
    install(g.SVGElement, NS_SVG);
    install(g.MathMLElement, 'http://www.w3.org/1998/Math/MathML');
    // activeElement and hasFocus() are members of Document.prototype.  A document of no window (one a script made) has its body (or null)
    // as its active element and does not have the focus, and one of a window has it while it or a frame in it has the focus of the program's window; the getter of body is also the check that this is a document.
    var DocumentProto = g.Document.prototype;
    var DOCUMENT_BODY = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(DocumentProto, 'body').get);
    if (!('activeElement' in DocumentProto)) {
      accessor(DocumentProto, 'activeElement', REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get activeElement() {
        var body = DOCUMENT_BODY(this), el = null;
        if (this === document) {
          el = native.focused();
          if (el === undefined) el = focused && focused.isConnected ? focused : null;
        }
        return el || body;
      } }, 'activeElement').get, undefined);
    }
    def(DocumentProto, 'hasFocus', function hasFocus() {
      DOCUMENT_BODY(this);
      return native.hasFocus(this);
    });
  })();
