// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Custom elements (https://html.spec.whatwg.org/multipage/custom-elements.html): definitions, upgrades of the elements in the
  // document and in shadow trees, creation by createElement and by `new`, and the connected, disconnected and attribute callbacks
  // (the last three from a MutationObserver, so a little after the change).
  if (!g.customElements && typeof g.HTMLElement === 'function' && typeof document !== 'undefined') (function () {
    var Native = g.HTMLElement, NS = 'http://www.w3.org/1999/xhtml';
    var byName = new Map(), byCtor = new Map(), waiting = new Map(), pending = null, observed = new WeakMap(), live = new WeakSet(), touched = null;
    var createElement = document.createElement, createElementNS = document.createElementNS;
    function validName(name) {
      return /^[a-z][-.0-9_a-z]*-[-.0-9_a-z]*$/.test(name) &&
        ['annotation-xml', 'color-profile', 'font-face', 'font-face-src', 'font-face-uri', 'font-face-format', 'font-face-name', 'missing-glyph'].indexOf(name) < 0;
    }
    function report(e) {
      if (typeof g.reportError === 'function') g.reportError(e);
      else if (typeof console !== 'undefined') console.error(e);
    }
    function HTMLElementCtor() {
      var element, definition;
      if (pending !== null) {
        element = pending; pending = null;
        Object.setPrototypeOf(element, new.target.prototype);
        return element;
      }
      definition = new.target ? byCtor.get(new.target) : undefined;
      if (!definition) throw new TypeError('Illegal constructor');
      element = REFLECT_APPLY(createElementNS, document, [NS, definition.name]);
      Object.setPrototypeOf(element, new.target.prototype);
      hidden(element, '_ce', definition);
      native.setCustomState(element, true);
      return element;
    }
    HTMLElementCtor.prototype = Native.prototype;
    Object.defineProperty(Native.prototype, 'constructor', { value: HTMLElementCtor, writable: true, configurable: true, enumerable: false });
    Object.setPrototypeOf(HTMLElementCtor, Object.getPrototypeOf(Native));
    Object.defineProperty(HTMLElementCtor, 'name', { value: 'HTMLElement', configurable: true });
    def(g, 'HTMLElement', HTMLElementCtor);
    // The element interfaces made from the native HTMLElement inherit from the one just defined (HTMLAnchorElement's parent is HTMLElement).
    Object.getOwnPropertyNames(g).forEach(function (key) {
      var C;
      if (!/^HTML.*Element$/.test(key) || key === 'HTMLElement') return;
      C = g[key];
      if (typeof C === 'function' && Object.getPrototypeOf(C) === Native) Object.setPrototypeOf(C, HTMLElementCtor);
    });

    // What a definition keeps out of the page's reach (the page can reach the definition by the element's _ce): the callbacks and the
    // token of the script that defined it (native.incumbent()). An _ce the page made up is not in it, and runs nothing.
    var CE_PRIVATE = new SAFE_WEAK_MAP();
    // The callbacks run with the realm of the script that defined the element as the incumbent (HTML's callback context).
    function callback(element, name, args) {
      var p = WEAK_MAP_GET(CE_PRIVATE, element._ce), f;
      if (!p) return;
      f = p.callbacks[name];
      if (typeof f !== 'function') return;
      try {
        if (args.length === 0) native.callAs(p.by, f, element);
        else native.callAs(p.by, f, element, args[0], args[1], args[2], args[3]);
      } catch (e) { report(e); }
    }
    function connect(element) {
      if (live.has(element)) return;
      live.add(element);
      callback(element, 'connectedCallback', []);
    }
    function disconnect(element) {
      if (!live.has(element)) return;
      live.delete(element);
      callback(element, 'disconnectedCallback', []);
    }
    // An element made by createElement is defined while its constructor runs; an upgraded one is not (as if it failed) until it succeeds.
    function upgrade(element, sync) {
      var definition = byName.get(element.localName), attributes, i, a;
      if (!definition || element._ce || element.namespaceURI !== NS) return;
      hidden(element, '_ce', definition);
      native.setCustomState(element, sync === true);
      pending = element;
      try {
        var made = new definition.ctor();
        if (made !== element) throw new TypeError('The custom element constructor did not produce the element being upgraded.');
      } catch (e) {
        pending = null;
        native.setCustomState(element, false);
        report(e);
        return;
      }
      pending = null;
      native.setCustomState(element, true);
      if (definition.observedAttributes.length) {
        attributes = element.attributes;
        for (i = 0; i < attributes.length; i++) {
          a = attributes[i];
          if (definition.observedAttributes.indexOf(a.localName) >= 0) callback(element, 'attributeChangedCallback', [a.localName, null, a.value, a.namespaceURI]);
        }
      }
      if (element.isConnected) connect(element);
    }
    // Visits the root (an element), its descendants in tree order, then the same in the open shadow tree of each, and last the root's own.
    function walk(root, visit) {
      var list, roots, i;
      if (byName.size === 0) return;
      if (root.nodeType === 1) visit(root);
      list = root.querySelectorAll ? root.querySelectorAll('*') : [];
      for (i = 0; i < list.length; i++) visit(list[i]);
      roots = native.shadowRoots(root);
      for (i = 0; i < roots.length; i++) { watch(roots[i]); walk(roots[i], visit); }
      if (root.nodeType === 1 && root.shadowRoot) { watch(root.shadowRoot); walk(root.shadowRoot, visit); }
    }
    function upgradeTree(root) { walk(root, function (e) { if (byName.has(e.localName)) upgrade(e); }); }
    // What upgradeTree does once a name is defined, in the same order, for that name only: a page defines hundreds of names, each of
    // which would otherwise visit every element.  The selector is the name with each '.' escaped (else it reads as a class).
    function nameSelector(name) {
      var selector = '', i;
      if (name.indexOf('.') < 0) return name;
      for (i = 0; i < name.length; i++) selector += name[i] === '.' ? '\\.' : name[i];
      return selector;
    }
    function upgradeNamed(root, name, selector) {
      var list, roots, i;
      if (root.nodeType === 1 && root.localName === name) upgrade(root);
      list = root.querySelectorAll ? root.querySelectorAll(selector) : [];
      for (i = 0; i < list.length; i++) if (list[i].localName === name) upgrade(list[i]);
      roots = native.shadowRoots(root);
      for (i = 0; i < roots.length; i++) { watch(roots[i]); upgradeNamed(roots[i], name, selector); }
      if (root.nodeType === 1 && root.shadowRoot) { watch(root.shadowRoot); upgradeNamed(root.shadowRoot, name, selector); }
    }
    function connectedTree(root) { walk(root, function (e) { if (!e._ce && byName.has(e.localName)) upgrade(e); if (e._ce) { touched.push(e); if (e.isConnected) connect(e); } }); }
    function disconnectedTree(root) { walk(root, function (e) { if (e._ce) { touched.push(e); disconnect(e); } }); }
    function handle(records) {
      var i, j, r, n, e;
      touched = [];
      for (i = 0; i < records.length; i++) {
        r = records[i];
        if (r.type === 'attributes') {
          n = r.target;
          if (n._ce && n._ce.observedAttributes.indexOf(r.attributeName) >= 0)
            callback(n, 'attributeChangedCallback', [r.attributeName, r.oldValue, r.attributeNamespace === null ? n.getAttribute(r.attributeName) : n.getAttributeNS(r.attributeNamespace, r.attributeName), r.attributeNamespace]);
          continue;
        }
        for (j = 0; j < r.removedNodes.length; j++) if (r.removedNodes[j].nodeType === 1) disconnectedTree(r.removedNodes[j]);
        for (j = 0; j < r.addedNodes.length; j++) if (r.addedNodes[j].nodeType === 1 && r.addedNodes[j].isConnected) connectedTree(r.addedNodes[j]);
      }
      for (i = 0; i < touched.length; i++) {
        e = touched[i];
        if (e.isConnected) connect(e); else disconnect(e);
      }
      touched = null;
    }
    // The trees are watched from the first definition on: until then there is nothing to upgrade or call, and the records an observer
    // keeps until they are delivered would keep removed nodes alive.  A shadow root attached before then waits in early.
    // Attribute changes are observed only for the names some definition lists in its observedAttributes.  When a definition adds a
    // name, the roots are observed again with the longer list (a root's options are replaced by observing it again): the document by
    // define, the shadow roots by the walk of the document that define runs next, each when it is met.  A closed shadow root, and a
    // shadow root whose host is outside the document, is not met by that walk; it is observed for every attribute (marked -1) until
    // it is connected, when the walk of the connected tree meets it.  Past FILTER_MAX names the filter costs more than it saves, so
    // every root is observed for every attribute and is not observed again.
    var FILTER_MAX = 32;
    var observer = new MutationObserver(handle), watching = false, early = [], filterNames = [], generation = 0, unfiltered = false;
    // A root the document walk cannot reach (closed, under a closed root, or off the document) keeps watching every attribute.
    function reachable(root) {
      var r = root;
      while (r !== document && r.host) {
        if (r.mode === 'closed' || !r.host.isConnected) return false;
        r = r.host.getRootNode();
      }
      return r === document;
    }
    function watch(root) {
      if (!watching) { if (early.indexOf(root) < 0) early.push(root); return; }
      if (!reachable(root)) {
        if (observed.get(root) === -1) return;
        observed.set(root, -1);
        MUTATION_OBSERVER_OBSERVE(observer, root, { childList: true, subtree: true, attributes: true, attributeOldValue: true });
        return;
      }
      if (observed.get(root) === generation) return;
      observed.set(root, generation);
      if (unfiltered) MUTATION_OBSERVER_OBSERVE(observer, root, { childList: true, subtree: true, attributes: true, attributeOldValue: true });
      else if (filterNames.length) MUTATION_OBSERVER_OBSERVE(observer, root, { childList: true, subtree: true, attributeFilter: filterNames, attributeOldValue: true });
      else MUTATION_OBSERVER_OBSERVE(observer, root, { childList: true, subtree: true });
    }
    function startWatching() {
      var roots = early;
      if (watching) return;
      watching = true;
      early = [];
      watch(document);
      roots.forEach(watch);
    }
    function define(name, ctor) {
      var proto, callbacks = OBJECT_CREATE(null), names = ['connectedCallback', 'disconnectedCallback', 'attributeChangedCallback', 'adoptedCallback'], list, i, definition;
      name = String(name);
      if (typeof ctor !== 'function') throw new TypeError("Failed to execute 'define' on 'CustomElementRegistry': The callback provided as parameter 2 is not a constructor.");
      if (!validName(name)) throw new DOMException("Failed to execute 'define' on 'CustomElementRegistry': \"" + name + '" is not a valid custom element name', 'SyntaxError');
      if (byName.has(name)) throw new DOMException("Failed to execute 'define' on 'CustomElementRegistry': the name \"" + name + '" has already been used with this registry', 'NotSupportedError');
      if (byCtor.has(ctor)) throw new DOMException("Failed to execute 'define' on 'CustomElementRegistry': this constructor has already been used with this registry", 'NotSupportedError');
      proto = ctor.prototype;
      for (i = 0; i < names.length; i++) callbacks[names[i]] = proto ? proto[names[i]] : undefined;
      list = ctor.observedAttributes;
      list = list && typeof callbacks.attributeChangedCallback === 'function' ? Array.from(list).map(String) : [];
      definition = { name: name, ctor: ctor, observedAttributes: list };
      WEAK_MAP_SET(CE_PRIVATE, definition, { by: native.incumbent(), callbacks: callbacks });
      byName.set(name, definition);
      byCtor.set(ctor, definition);
      for (i = 0; i < list.length && !unfiltered; i++) {
        if (filterNames.indexOf(list[i]) >= 0) continue;
        if (filterNames.length >= FILTER_MAX) unfiltered = true;
        else filterNames.push(list[i]);
        generation++;
      }
      startWatching();
      watch(document);
      upgradeNamed(document, name, nameSelector(name));
      if (waiting.has(name)) { waiting.get(name).resolve(ctor); waiting.delete(name); }
    }
    var registry = {
      define: define,
      get: function (name) { var d = byName.get(String(name)); return d ? d.ctor : undefined; },
      getName: function (ctor) { var d = byCtor.get(ctor); return d ? d.name : null; },
      whenDefined: function (name) {
        var d, entry;
        name = String(name);
        if (!validName(name)) return PROMISE_REJECT(new DOMException("Failed to execute 'whenDefined' on 'CustomElementRegistry': \"" + name + '" is not a valid custom element name', 'SyntaxError'));
        d = byName.get(name);
        if (d) return PROMISE_RESOLVE(d.ctor);
        entry = waiting.get(name);
        if (!entry) {
          entry = {};
          entry.promise = new SAFE_PROMISE(function (resolve) { entry.resolve = resolve; });
          waiting.set(name, entry);
        }
        return entry.promise;
      },
      upgrade: function (root) { if (root && root.nodeType) upgradeTree(root); }
    };
    Object.defineProperty(registry, Symbol.toStringTag, { value: 'CustomElementRegistry', configurable: true });
    def(g, 'customElements', registry);
    document.createElement = function createElement() {
      var element = REFLECT_APPLY(createElementOriginal, this, arguments);
      if (this === document && element && byName.has(element.localName) && element.namespaceURI === NS) upgrade(element, true);
      return element;
    };
    var createElementOriginal = createElement;
    document.createElementNS = function createElementNS(ns, name) {
      var element = REFLECT_APPLY(createElementNSOriginal, this, arguments);
      if (this === document && element && ns === NS && byName.has(element.localName)) upgrade(element, true);
      return element;
    };
    var createElementNSOriginal = createElementNS;
    // importNode of this document builds its custom elements before it returns, in tree order (a template's content stamped into the page).
    var importDescriptor = g.Document && Object.getOwnPropertyDescriptor(g.Document.prototype, 'importNode');
    if (importDescriptor && typeof importDescriptor.value === 'function') {
      var importNodeOriginal = importDescriptor.value;
      importDescriptor.value = { importNode: function importNode(node) {
        var imported = REFLECT_APPLY(importNodeOriginal, this, arguments);
        if (this === document && byName.size && imported) upgradeTree(imported);
        return imported;
      } }.importNode;
      Object.defineProperty(g.Document.prototype, 'importNode', importDescriptor);
    }
    // The document's parsed elements are upgraded when the page has been read, and a shadow root attached later is watched.
    var attach = g.Element && g.Element.prototype.attachShadow;
    if (attach) def(g.Element.prototype, 'attachShadow', function attachShadow() { var root = REFLECT_APPLY(attach, this, arguments); watch(root); return root; });
    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', function () { if (byName.size) upgradeTree(document); });
  })();
