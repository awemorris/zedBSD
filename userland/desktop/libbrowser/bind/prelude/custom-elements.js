// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Custom elements (https://html.spec.whatwg.org/multipage/custom-elements.html): definitions, upgrades of the elements in the
  // document and in shadow trees, creation by createElement and by `new`, and the connected, disconnected and attribute callbacks
  // (the last three from a MutationObserver whose records are delivered where the change's call ends).
  if (!g.customElements && typeof g.HTMLElement === 'function' && typeof document !== 'undefined') (function () {
    var Native = g.HTMLElement, NS = 'http://www.w3.org/1999/xhtml';
    var byName = new Map(), byCtor = new Map(), waiting = new Map(), observed = new SAFE_WEAK_MAP(), live = new SAFE_WEAK_MAP(), touched = null;
    var createElement = document.createElement, createElementNS = document.createElementNS;
    // The attribute callbacks pass the value the attribute has when they run, read with the element's own methods (a page may replace them).
    var getAttribute = g.Element.prototype.getAttribute, getAttributeNS = g.Element.prototype.getAttributeNS;
    // What a constructor's result is checked with when createElement makes the element (the platform's own getters throw on a non-node).
    var nodeTypeOf = Object.getOwnPropertyDescriptor(g.Node.prototype, 'nodeType').get;
    var namespaceOf = Object.getOwnPropertyDescriptor(g.Element.prototype, 'namespaceURI').get;
    var localNameOf = Object.getOwnPropertyDescriptor(g.Element.prototype, 'localName').get;
    var prefixOf = Object.getOwnPropertyDescriptor(g.Element.prototype, 'prefix').get, hasAttributesOf = g.Element.prototype.hasAttributes;
    var hasAttributeOf = g.Element.prototype.hasAttribute;
    var hasChildNodesOf = g.Node.prototype.hasChildNodes, parentOf = Object.getOwnPropertyDescriptor(g.Node.prototype, 'parentNode').get;
    var documentOf = Object.getOwnPropertyDescriptor(g.Node.prototype, 'ownerDocument').get;
    var SAFE_ARRAY = Array, ARRAY_IS_ARRAY = Array.isArray, ARRAY_FROM = Array.from;
    // What an element that failed to be made takes as its prototype, kept now (a page may remove the interface).
    var UNKNOWN_PROTOTYPE = typeof g.HTMLUnknownElement === 'function' ? g.HTMLUnknownElement.prototype : Native.prototype;
    // A valid custom element name: a lower case letter, then anything but white space, "/", ">", U+0000 and upper case letters, with a "-".
    function validName(name) {
      return /^[a-z][^\0\t\n\f\r />A-Z]*$/.test(name) && name.indexOf('-') > 0 &&
        ['annotation-xml', 'color-profile', 'font-face', 'font-face-src', 'font-face-uri', 'font-face-format', 'font-face-name', 'missing-glyph'].indexOf(name) < 0;
    }
    function report(e) {
      if (typeof g.reportError === 'function') g.reportError(e);
      else if (typeof console !== 'undefined') console.error(e);
    }
    // Each definition has its own construction stack (in its private part): the element an upgrade builds is taken by the
    // constructor of that definition only, so another custom element's constructor (or HTMLElement's own) run before super() does
    // not take it.  A taken entry is left as CONSTRUCTED, and a second taker fails.
    var CONSTRUCTED = OBJECT_CREATE(null);
    function HTMLElementCtor() {
      var definition = new.target ? byCtor.get(new.target) : undefined, stack, element;
      if (!definition) throw new TypeError("Failed to construct 'HTMLElement': Illegal constructor");
      stack = WEAK_MAP_GET(CE_PRIVATE, definition).stack;
      if (stack.length) {
        element = stack[stack.length - 1];
        if (element === CONSTRUCTED) throw new TypeError("Failed to construct 'HTMLElement': This instance is already constructed");
        OBJECT_SET_PROTOTYPE_OF(element, new.target.prototype);
        stack[stack.length - 1] = CONSTRUCTED;
        return element;
      }
      element = REFLECT_APPLY(createElementNS, document, [NS, definition.name]);
      OBJECT_SET_PROTOTYPE_OF(element, new.target.prototype);
      hidden(element, '_ce', definition);
      native.setCustomState(element, true, WEAK_MAP_GET(CE_PRIVATE, definition).form, WEAK_MAP_GET(CE_PRIVATE, definition).noShadow);
      return element;
    }
    HTMLElementCtor.prototype = Native.prototype;
    OBJECT_DEFINE_PROPERTY(Native.prototype, 'constructor', { value: HTMLElementCtor, writable: true, configurable: true, enumerable: false });
    Object.setPrototypeOf(HTMLElementCtor, Object.getPrototypeOf(Native));
    OBJECT_DEFINE_PROPERTY(HTMLElementCtor, 'name', { value: 'HTMLElement', configurable: true });
    def(g, 'HTMLElement', HTMLElementCtor);
    // The element interfaces made from the native HTMLElement inherit from the one just defined (HTMLAnchorElement's parent is HTMLElement).
    native.adoptChildren(Native, HTMLElementCtor);

    // What a definition keeps out of the page's reach (the page can reach the definition by the element's _ce): the callbacks and the
    // token of the script that defined it (native.incumbent()). An _ce the page made up is not in it, and runs nothing.
    var CE_PRIVATE = new SAFE_WEAK_MAP();
    // The definition of an element whose construction failed (not in CE_PRIVATE, so it runs nothing).
    var FAILED = {};
    // The definition an element is being upgraded with while its constructor runs (its _ce is FAILED until it succeeds).
    var BUILDING = new SAFE_WEAK_MAP();
    // What the definition of an element being made or made keeps (its CE_PRIVATE record), or undefined when it has none.
    function definitionOf(element) {
      var definition = WEAK_MAP_GET(BUILDING, element);
      if (definition === undefined) {
        if (element === null || typeof element !== 'object') return undefined;
        definition = element._ce;
      }
      return definition ? WEAK_MAP_GET(CE_PRIVATE, definition) : undefined;
    }
    native.shared.definitionOf = definitionOf;
    // The callbacks run with the realm of the script that defined the element as the incumbent (HTML's callback context).
    function callback(element, name, args) {
      var p = WEAK_MAP_GET(CE_PRIVATE, element._ce), f;
      if (!p) return;
      f = p.callbacks[name];
      if (typeof f !== 'function') return;
      try {
        if (args.length === 0) native.callAs(p.by, f, element);
        else if (args.length === 1) native.callAs(p.by, f, element, args[0]);
        else if (args.length === 2) native.callAs(p.by, f, element, args[0], args[1]);
        else native.callAs(p.by, f, element, args[0], args[1], args[2], args[3]);
      } catch (e) { report(e); }
    }
    function connect(element) {
      if (WEAK_MAP_GET(live, element) !== undefined) return;
      WEAK_MAP_SET(live, element, true);
      callback(element, 'connectedCallback', []);
    }
    function disconnect(element) {
      if (WEAK_MAP_GET(live, element) === undefined) return;
      WEAK_MAP_DELETE(live, element);
      callback(element, 'disconnectedCallback', []);
    }
    // What a form-associated element was last told: its form owner and whether it was disabled (none and not, before the first).
    var FORM_STATE = new SAFE_WEAK_MAP();
    // Tells a form-associated element of the form owner and disabledness that are new to it, the form first, or the disabledness
    // first when ownFirst (its own disabled attribute, after its upgrade).  What it was told is kept before a callback runs, so a
    // change a callback makes is told once.
    function formNews(element, form, disabled, ownFirst) {
      var state = WEAK_MAP_GET(FORM_STATE, element), newForm, newDisabled;
      newForm = (state === undefined ? null : state.form) !== form;
      newDisabled = (state === undefined ? false : state.disabled) !== disabled;
      if (!newForm && !newDisabled) return;
      WEAK_MAP_SET(FORM_STATE, element, { __proto__: null, form: form, disabled: disabled });
      if (ownFirst && newDisabled) callback(element, 'formDisabledCallback', [disabled]);
      if (newForm) callback(element, 'formAssociatedCallback', [form]);
      if (!ownFirst && newDisabled) callback(element, 'formDisabledCallback', [disabled]);
    }
    // What is wrong with the result of a constructor run by the method named by sync (null for the parser) to make an element of the name element has
    // (HTML's checks, in their order, with Chromium's messages), or null when it may be returned.
    function wrongResult(element, made, sync) {
      var html = false, why = null, start = sync === null ? 'The result must ' : "Failed to execute '" + sync + "' on 'Document': The result must ";
      try { html = REFLECT_APPLY(nodeTypeOf, made, []) === 1 && REFLECT_APPLY(namespaceOf, made, []) === NS; } catch (ignored) { html = false; }
      if (!html) return new TypeError(start + 'implement HTMLElement interface');
      if (REFLECT_APPLY(hasAttributesOf, made, [])) why = 'not have attributes';
      else if (REFLECT_APPLY(hasChildNodesOf, made, [])) why = 'not have children';
      else if (REFLECT_APPLY(parentOf, made, []) !== null) why = 'not have a parent';
      else if (REFLECT_APPLY(documentOf, made, []) !== document) why = 'be in the same document';
      else if (REFLECT_APPLY(localNameOf, made, []) !== REFLECT_APPLY(localNameOf, element, [])) why = 'have the same localName';
      return why === null ? null : new SAFE_DOM_EXCEPTION(start + why, 'NotSupportedError');
    }
    // The error of an element the parser could not build, kept by the element that stands for it until it is in the tree (after
    // the microtasks of its constructor), and whether it is the browser's own (a wrong result) or what the constructor threw.
    var PARSE_ERRORS = new SAFE_WEAK_MAP();
    // createElement and createElementNS (named by sync) build element, defined while its constructor runs, and return the
    // constructor's result when it passes the checks (another element of the name too).  Otherwise the error is reported and a new
    // HTMLUnknownElement of the name and prefix is returned, which keeps FAILED as its definition; an element the constructor built
    // stays built.  For the parser (sync null) the error is reported later (PARSE_ERRORS).
    function make(element, sync) {
      var definition = byName.get(localNameGet(element)), p = WEAK_MAP_GET(CE_PRIVATE, definition), stack = p.stack, made, error, threw = false, wrong = false, prefix, failed;
      hidden(element, '_ce', definition);
      native.setCustomState(element, true, p.form, p.noShadow);
      REFLECT_DEFINE_PROPERTY(stack, stack.length, { __proto__: null, value: element, writable: true, enumerable: true, configurable: true });
      try { made = new definition.ctor(); } catch (e) { threw = true; error = e; }
      stack.length = stack.length - 1;
      if (!threw) { error = wrongResult(element, made, sync); threw = wrong = error !== null; }
      if (!threw) return made;
      if (sync !== null) report(error);
      prefix = REFLECT_APPLY(prefixOf, element, []);
      failed = REFLECT_APPLY(createElementNS, document, [NS, prefix === null ? definition.name : prefix + ':' + definition.name]);
      hidden(failed, '_ce', FAILED);
      native.setCustomState(failed, false);
      OBJECT_SET_PROTOTYPE_OF(failed, UNKNOWN_PROTOTYPE);
      if (sync === null) WEAK_MAP_SET(PARSE_ERRORS, failed, { __proto__: null, error: error, wrong: wrong });
      return failed;
    }
    // The arguments of the attributeChangedCallback calls for the attributes of element that its definition observes, read all
    // before the first call.
    function observedAttributesOf(definition, element) {
      var attributes, i, a, initial = [];
      if (!definition.observedAttributes.length) return initial;
      attributes = element.attributes;
      for (i = 0; i < attributes.length; i++) {
        a = attributes[i];
        if (definition.observedAttributes.indexOf(a.localName) >= 0) REFLECT_DEFINE_PROPERTY(initial, initial.length, { __proto__: null, value: [a.localName, null, a.value, a.namespaceURI], writable: true, enumerable: true, configurable: true });
      }
      return initial;
    }
    // A form-associated element hears of the form and disabledness it was built in.
    function formNewsBuilt(element, p) {
      if (p.form) formNews(element, native.internalsForm(element), native.controlDisabled(element), REFLECT_APPLY(hasAttributeOf, element, ['disabled']));
    }
    // What the page's parser asks as it reads a custom element (step 0: given is a name and the element is built from it, or
    // undefined when the name is not defined; 1: the element's attributes are on; 2: it is in the tree).
    function parsed(step, given) {
      var initial, i, element, failure;
      if (step === 0) {
        if (!byName.has(given)) return undefined;
        element = REFLECT_APPLY(createElementNS, document, [NS, given]);
        return make(element, null);
      }
      failure = step === 2 ? WEAK_MAP_GET(PARSE_ERRORS, given) : undefined;
      if (failure !== undefined) {
        WEAK_MAP_DELETE(PARSE_ERRORS, given);
        // A wrong result was found by the browser while it read the document, and is reported as the document's.
        if (failure.wrong) native.reportAsDocument(failure.error);
        else report(failure.error);
        return undefined;
      }
      if (!ours(given)) return undefined;
      if (step === 1) {
        // Its form attribute is on now: the form it names is looked for as the ids change.
        if (WEAK_MAP_GET(CE_PRIVATE, given._ce).form) native.setCustomState(given, true, true);
        initial = observedAttributesOf(given._ce, given);
        for (i = 0; i < initial.length; i++) callback(given, 'attributeChangedCallback', initial[i]);
      } else if (isConnectedGet(given)) {
        connect(given);
        formNewsBuilt(given, WEAK_MAP_GET(CE_PRIVATE, given._ce));
      }
      return undefined;
    }
    native.setCustomParseHook(parsed);
    // An upgraded element is not defined (as if it failed) until its constructor succeeds: it keeps FAILED as its definition until
    // then, so no callback runs for it while its constructor moves it or changes it.  A failed element keeps FAILED as its
    // definition: it is not upgraded again, and no callback runs for it.
    // The attribute callbacks of an upgrade pass the values the attributes had before its constructor ran.
    function upgrade(element) {
      var definition = byName.get(localNameGet(element)), i, p, stack, initial;
      if (!definition || element._ce || namespaceGet(element) !== NS) return;
      p = WEAK_MAP_GET(CE_PRIVATE, definition);
      hidden(element, '_ce', FAILED);
      // It is a form-associated element from here, so that its constructor can give it a value and a validity.
      native.setCustomState(element, false, p.form, p.noShadow);
      initial = observedAttributesOf(definition, element);
      stack = p.stack;
      REFLECT_DEFINE_PROPERTY(stack, stack.length, { __proto__: null, value: element, writable: true, enumerable: true, configurable: true });
      WEAK_MAP_SET(BUILDING, element, definition);
      try {
        var made = new definition.ctor();
        if (made !== element) throw new TypeError('custom element constructors must call super() first and must not return a different object');
      } catch (e) {
        WEAK_MAP_DELETE(BUILDING, element);
        stack.length = stack.length - 1;
        hidden(element, '_ce', FAILED);
        native.setCustomState(element, false, false);
        report(e);
        return;
      }
      WEAK_MAP_DELETE(BUILDING, element);
      stack.length = stack.length - 1;
      hidden(element, '_ce', definition);
      native.setCustomState(element, true);
      for (i = 0; i < initial.length; i++) callback(element, 'attributeChangedCallback', initial[i]);
      if (isConnectedGet(element)) connect(element);
      formNewsBuilt(element, p);
    }
    // The elements of root (when an element) and its shadow-including descendants a definition concerns (native.customTree), in
    // shadow-including tree order, closed shadow trees too.  With sweep, each shadow root met is watched first.
    function concerned(root, name, sweep) {
      var roots = sweep ? [] : undefined, list = native.customTree(root, name, roots), i;
      for (i = 0; sweep && i < roots.length; i++) watch(roots[i]);
      return list;
    }
    function walk(root, visit) {
      var list, i;
      if (byName.size === 0) return;
      list = concerned(root, null, true);
      for (i = 0; i < list.length; i++) visit(list[i]);
    }
    function upgradeTree(root) { walk(root, function (e) { if (byName.has(localNameGet(e))) upgrade(e); }); }
    // Whether an element is built by one of this registry's definitions (an element of another window's registry may come by too).
    function ours(e) { return !!e._ce && !!WEAK_MAP_GET(CE_PRIVATE, e._ce); }
    // Only the elements of this document are upgraded: one with no browsing context (createHTMLDocument, DOMParser) or another
    // window's has no definitions of this registry, though a built element moved into it still hears of its connection.
    function connectedTree(root) { var mine = ownerDocumentGet(root) === document; walk(root, function (e) { if (mine && !e._ce && byName.has(localNameGet(e))) upgrade(e); if (ours(e)) { append(touched, e); if (isConnectedGet(e)) connect(e); } }); }
    function disconnectedTree(root) { walk(root, function (e) { if (ours(e)) { append(touched, e); disconnect(e); } }); }
    // A tree that moved inside its document: each built element hears of the move, or, without a callback for it, that it left and came back.
    function movedTree(root) {
      walk(root, function (e) {
        if (!ours(e) || !isConnectedGet(e)) return;
        append(touched, e);
        if (typeof WEAK_MAP_GET(CE_PRIVATE, e._ce).callbacks.connectedMoveCallback === 'function') callback(e, 'connectedMoveCallback', []);
        else { disconnect(e); connect(e); }
      });
    }
    // What a record says, read with the platform's own getters (a page may replace them).
    var RECORD = g.MutationRecord.prototype, recordType = nodeGetter(RECORD, 'type'), recordTarget = nodeGetter(RECORD, 'target'),
        recordNext = nodeGetter(RECORD, 'nextSibling'), recordPrevious = nodeGetter(RECORD, 'previousSibling'),
        recordOld = nodeGetter(RECORD, 'oldValue'), recordName = nodeGetter(RECORD, 'attributeName'),
        recordNamespace = nodeGetter(RECORD, 'attributeNamespace'), recordAdded = nodeGetter(RECORD, 'addedNodes'),
        recordRemoved = nodeGetter(RECORD, 'removedNodes'), listLength = nodeGetter(g.NodeList.prototype, 'length');
    // Adds a value to the end of one of the prelude's arrays, without the methods and setters a page may put on Array.prototype.
    function append(a, v) {
      REFLECT_DEFINE_PROPERTY(a, a.length, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true });
    }
    function handle(records) {
      var i, j, r, n, e, type, target, removed, added, outer = touched;
      touched = [];
      for (i = 0; i < records.length; i++) {
        r = records[i];
        type = recordType(r);
        target = recordTarget(r);
        if (type === 'attributes') {
          n = target;
          if (ours(n) && n._ce.observedAttributes.indexOf(recordName(r)) >= 0)
            callback(n, 'attributeChangedCallback', [recordName(r), recordOld(r), recordNamespace(r) === null ? REFLECT_APPLY(getAttribute, n, [recordName(r)]) : REFLECT_APPLY(getAttributeNS, n, [recordNamespace(r), recordName(r)]), recordNamespace(r)]);
          continue;
        }
        // A built custom element that changed documents (the old one, then the new one).  The new document is watched from then
        // on, with the shadow roots it has, so a later move or removal in it is heard of.
        if (type === 'adopted') {
          n = target;
          if (ours(n)) { watchDocument(recordNext(r)); callback(n, 'adoptedCallback', [recordPrevious(r), recordNext(r)]); append(touched, n); }
          continue;
        }
        if (type === 'moved') { movedTree(target); continue; }
        // A form-associated element's form owner or disabledness may have changed: the record holds both as they were then.
        if (type === 'forms') { n = target; if (ours(n)) formNews(n, recordPrevious(r), recordNext(r) !== null, false); continue; }
        if (type === 'formreset') { if (ours(target)) callback(target, 'formResetCallback', []); continue; }
        // A copy or a parsed fragment a call made: its elements are built before the call returns.
        if (type === 'made') { upgradeTree(target); continue; }
        removed = recordRemoved(r);
        for (j = 0; j < listLength(removed); j++) if (nodeTypeGet(removed[j]) === 1) disconnectedTree(removed[j]);
        added = recordAdded(r);
        for (j = 0; j < listLength(added); j++) if (nodeTypeGet(added[j]) === 1 && isConnectedGet(added[j])) connectedTree(added[j]);
      }
      for (i = 0; i < touched.length; i++) {
        e = touched[i];
        if (isConnectedGet(e)) connect(e); else disconnect(e);
      }
      touched = outer;
    }
    // The trees are watched from the first definition on: until then there is nothing to upgrade or call, and the records an observer
    // keeps until they are delivered would keep removed nodes alive.  A shadow root attached before then is not noted: the first
    // definition's walk meets the ones in the document, and a root outside it is met when its host comes in.  The roots are watched
    // for their children only: a change of an attribute that some definition lists in its observedAttributes, on a
    // custom element that is built, reaches the observer wherever the element is (native.customAttributes, given the names).  Past
    // FILTER_MAX names every attribute of such an element does.
    var FILTER_MAX = 32;
    var observer = new MutationObserver(handle), watching = false, filterNames = [], unfiltered = false, swept = false;
    function watch(root) {
      if (!watching || WEAK_MAP_GET(observed, root) !== undefined) return;
      WEAK_MAP_SET(observed, root, true);
      MUTATION_OBSERVER_OBSERVE(observer, root, { childList: true, subtree: true });
    }
    // Another document a built element moved to, and the shadow roots in it (which may be older than the first definition).
    function watchDocument(other) {
      if (WEAK_MAP_GET(observed, other) !== undefined) return;
      watch(other);
      concerned(other, null, true);
    }
    function startWatching() {
      if (watching) return;
      watching = true;
      watch(document);
    }
    // observedAttributes as strings: an array by its elements (as Chromium reads one, not through an iterator a page may replace),
    // anything else by Array.from.
    function attributeNames(v) {
      var a = [], i, n;
      if (!ARRAY_IS_ARRAY(v)) v = REFLECT_APPLY(ARRAY_FROM, SAFE_ARRAY, [v]);
      n = v.length;
      for (i = 0; i < n; i++) REFLECT_DEFINE_PROPERTY(a, i, { __proto__: null, value: SAFE_STRING(v[i]), writable: true, enumerable: true, configurable: true });
      return a;
    }
    // Whether one of the prelude's arrays holds a value (its own elements only, not a method a page may put on Array.prototype).
    function listed(a, v) {
      var i;
      for (i = 0; i < a.length; i++) if (a[i] === v) return true;
      return false;
    }
    // The strings of a definition's disabledFeatures: an array by its elements, another object through its iterator.
    function featureNames(v) {
      if (v === null || (typeof v !== 'object' && typeof v !== 'function'))
        throw new SAFE_TYPE_ERROR("Failed to execute 'define' on 'CustomElementRegistry': The provided value cannot be converted to a sequence.");
      return attributeNames(v);
    }
    // A callback of a definition's prototype: a function, or undefined for none.
    function callbackOf(proto, name) {
      var f = proto[name];
      if (f !== undefined && typeof f !== 'function')
        throw new SAFE_TYPE_ERROR("Failed to execute 'define' on 'CustomElementRegistry': \"" + name + '" is not a function');
      return f;
    }
    function define(name, ctor) {
      var proto, callbacks = OBJECT_CREATE(null), names = ['connectedCallback', 'disconnectedCallback', 'connectedMoveCallback', 'adoptedCallback', 'attributeChangedCallback'], list, i, definition, found, grown = false, next, nextUnfiltered;
      var features, form, formNames = ['formAssociatedCallback', 'formResetCallback', 'formDisabledCallback', 'formStateRestoreCallback'];
      name = String(name);
      if (!native.isConstructor(ctor)) throw new TypeError("Failed to execute 'define' on 'CustomElementRegistry': The callback provided as parameter 2 is not a constructor.");
      if (!validName(name)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': \"" + name + '" is not a valid custom element name', 'SyntaxError');
      if (byName.has(name)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': the name \"" + name + '" is defined already', 'NotSupportedError');
      if (byCtor.has(ctor)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': this class is defined under a name already", 'NotSupportedError');
      proto = ctor.prototype;
      if (proto === null || (typeof proto !== 'object' && typeof proto !== 'function'))
        throw new SAFE_TYPE_ERROR("Failed to execute 'define' on 'CustomElementRegistry': constructor prototype is not an object");
      for (i = 0; i < names.length; i++) callbacks[names[i]] = callbackOf(proto, names[i]);
      list = ctor.observedAttributes;
      list = list && typeof callbacks.attributeChangedCallback === 'function' ? attributeNames(list) : [];
      features = ctor.disabledFeatures;
      features = features === undefined ? [] : featureNames(features);
      // A form-associated definition keeps the form's callbacks too; each must be a function when it has one.
      form = !!ctor.formAssociated;
      if (form) {
        for (i = 0; i < formNames.length; i++) callbacks[formNames[i]] = callbackOf(proto, formNames[i]);
      }
      // The observer hears of the longer list before anything is kept: a failure leaves the definitions and the list as they were.
      // The list is a new array the native reads by index (not by the iterator a page may replace), defined without the setters a
      // page may put on Array.prototype.
      next = [];
      for (i = 0; i < filterNames.length; i++) REFLECT_DEFINE_PROPERTY(next, i, { __proto__: null, value: filterNames[i], writable: true, enumerable: true, configurable: true });
      nextUnfiltered = unfiltered;
      for (i = 0; i < list.length && !nextUnfiltered; i++) {
        if (listed(next, list[i])) continue;
        if (next.length >= FILTER_MAX) nextUnfiltered = true;
        else REFLECT_DEFINE_PROPERTY(next, next.length, { __proto__: null, value: list[i], writable: true, enumerable: true, configurable: true });
        grown = true;
      }
      // The first definition makes the observer the one of the window's custom elements (an adoption reaches it wherever the element is).
      if (grown || !watching) {
        native.customAttributes(observer, nextUnfiltered ? null : next);
        filterNames = next;
        unfiltered = nextUnfiltered;
      }
      definition = { name: name, ctor: ctor, observedAttributes: list };
      WEAK_MAP_SET(CE_PRIVATE, definition, { by: native.incumbent(), callbacks: callbacks, stack: [], form: form,
        noInternals: listed(features, 'internals'), noShadow: listed(features, 'shadow') });
      byName.set(name, definition);
      byCtor.set(ctor, definition);
      // A definition with form callbacks has the changes of its elements' forms recorded.
      if (form && (typeof callbacks.formAssociatedCallback === 'function' || typeof callbacks.formResetCallback === 'function' || typeof callbacks.formDisabledCallback === 'function')) native.customForms();
      startWatching();
      // The candidates are the elements of the name only; the shadow roots are met (and watched) by the first definition's walk and by the ones that add a name.
      found = concerned(document, name, !swept || grown);
      swept = true;
      for (i = 0; i < found.length; i++) upgrade(found[i]);
      if (waiting.has(name)) { waiting.get(name).resolve(ctor); waiting.delete(name); }
    }
    // The registry is the window's one instance of CustomElementRegistry, which a page cannot make (a registry of a scope of its own
    // is not supported).  An operation works on the registry it is called on, of this window or of another, and refuses another value.
    class CustomElementRegistry {
      constructor() { throw illegalConstructor('CustomElementRegistry', new.target); }
    }
    function operationsOf(value) {
      var state = WEAK_MAP_GET(REGISTRY, value);
      return state === undefined || !OBJECT_HAS_OWN(state, 'customElements') ? null : state.customElements;
    }
    function registryOf(value) {
      var operations = operationsOf(value);
      if (operations === null) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return operations;
    }
    // An operation's required arguments (WebIDL throws when fewer are given).
    function needs(count, given, name) {
      if (given < count) throw new SAFE_TYPE_ERROR("Failed to execute '" + name + "' on 'CustomElementRegistry': " + count + ' argument' + (count === 1 ? '' : 's') + ' required, but only ' + given + ' present.');
    }
    var operations = {
      __proto__: null,
      define: define,
      get: function (name) { var d = byName.get(String(name)); return d ? d.ctor : undefined; },
      getName: function (ctor) { var d = byCtor.get(ctor); return d ? d.name : null; },
      whenDefined: function (name) {
        var d, entry;
        name = String(name);
        if (!validName(name)) return PROMISE_REJECT(new SAFE_DOM_EXCEPTION("Failed to execute 'whenDefined' on 'CustomElementRegistry': \"" + name + '" is not a valid custom element name', 'SyntaxError'));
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
      // A tree of another document (a template's contents are one) has no definitions of this registry.
      upgrade: function (root) { if ((nodeTypeGet(root) === 9 ? root : ownerDocumentGet(root)) === document) upgradeTree(root); }
    };
    def(CustomElementRegistry.prototype, 'define', { define(name, constructor) { var operations = registryOf(this); needs(2, arguments.length, 'define'); operations.define(name, constructor); } }.define);
    def(CustomElementRegistry.prototype, 'get', { get(name) { var operations = registryOf(this); needs(1, arguments.length, 'get'); return operations.get(name); } }.get);
    def(CustomElementRegistry.prototype, 'getName', { getName(constructor) { var operations = registryOf(this); needs(1, arguments.length, 'getName'); return operations.getName(constructor); } }.getName);
    def(CustomElementRegistry.prototype, 'upgrade', { upgrade(root) { var operations = registryOf(this); needs(1, arguments.length, 'upgrade'); operations.upgrade(root); } }.upgrade);
    def(CustomElementRegistry.prototype, 'whenDefined', { whenDefined(name) {
      // An operation that gives a promise rejects it rather than throws.
      var operations = operationsOf(this);
      if (operations === null) return PROMISE_REJECT(new SAFE_TYPE_ERROR('Illegal invocation'));
      try { needs(1, arguments.length, 'whenDefined'); } catch (e) { return PROMISE_REJECT(e); }
      return operations.whenDefined(name);
    } }.whenDefined);
    tag(CustomElementRegistry, 'CustomElementRegistry');
    def(g, 'CustomElementRegistry', CustomElementRegistry);
    var registry = OBJECT_CREATE(CustomElementRegistry.prototype);
    WEAK_MAP_SET(REGISTRY, registry, { __proto__: null, customElements: operations });
    windowValue('customElements', registry);
    // Validates the nullable CustomElementRegistry member of a dictionary argument (ShadowRootInit / ElementCreationOptions).
    function checkRegistryOption(options, method, iface, dict) {
      var value;
      if (options === null || options === undefined || (typeof options !== 'object' && typeof options !== 'function')) return;
      value = options.customElementRegistry;
      if (value !== undefined && value !== null && operationsOf(value) === null)
        throw new SAFE_TYPE_ERROR("Failed to execute '" + method + "' on '" + iface + "': Failed to read the 'customElementRegistry' property from '" + dict + "': Failed to convert value to 'CustomElementRegistry'.");
    }
    // createElement and createElementNS of this document build a defined custom element as they make it.  They stay operations of
    // Document.prototype, as the platform's are, and not members of the document itself.
    var createElementOriginal = createElement, createElementNSOriginal = createElementNS;
    def(g.Document.prototype, 'createElement', function createElement(localName) {
      if (arguments.length >= 2) checkRegistryOption(arguments[1], 'createElement', 'Document', 'ElementCreationOptions');
      var element = REFLECT_APPLY(createElementOriginal, this, arguments);
      if (this === document && element && byName.has(localNameGet(element)) && namespaceGet(element) === NS && !element._ce) return make(element, 'createElement');
      return element;
    });
    def(g.Document.prototype, 'createElementNS', function createElementNS(ns, name) {
      if (arguments.length >= 3) checkRegistryOption(arguments[2], 'createElementNS', 'Document', 'ElementCreationOptions');
      var element = REFLECT_APPLY(createElementNSOriginal, this, arguments);
      if (this === document && element && ns === NS && byName.has(localNameGet(element)) && !element._ce) return make(element, 'createElementNS');
      return element;
    });
    // importNode of this document builds its custom elements before it returns, in tree order (a template's content stamped into the page).
    var importDescriptor = g.Document && Object.getOwnPropertyDescriptor(g.Document.prototype, 'importNode');
    if (importDescriptor && typeof importDescriptor.value === 'function') {
      var importNodeOriginal = importDescriptor.value;
      importDescriptor.value = { importNode: function importNode(node) {
        var imported = REFLECT_APPLY(importNodeOriginal, this, arguments);
        if (this === document && byName.size && imported) upgradeTree(imported);
        return imported;
      } }.importNode;
      OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'importNode', importDescriptor);
    }
    // innerHTML, outerHTML, insertAdjacentHTML and setHTMLUnsafe parse in this document, so the custom elements of the fragment are
    // built before the call returns, in tree order, connected or not.  The new nodes of a connected tree are built where their
    // insertion is heard of (handle); those of a disconnected one here.  A template's contents belong to another document.
    function nodeGetter(P, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(P, name).get); }
    var nodeTypeGet = nodeGetter(g.Node.prototype, 'nodeType'), isConnectedGet = nodeGetter(g.Node.prototype, 'isConnected'),
        ownerDocumentGet = nodeGetter(g.Node.prototype, 'ownerDocument'), parentGet = nodeGetter(g.Node.prototype, 'parentNode'),
        firstGet = nodeGetter(g.Node.prototype, 'firstChild'), lastGet = nodeGetter(g.Node.prototype, 'lastChild'),
        previousGet = nodeGetter(g.Node.prototype, 'previousSibling'), nextGet = nodeGetter(g.Node.prototype, 'nextSibling'),
        localNameGet = nodeGetter(g.Element.prototype, 'localName'), namespaceGet = nodeGetter(g.Element.prototype, 'namespaceURI');
    // Where the call will put the parsed nodes: the children of a disconnected container after one node (from the first when null)
    // and before another (to the end when null), or null when none is built here.
    function parsedPlace(node, where) {
      var type, p;
      if (byName.size === 0) return null;
      try { type = nodeTypeGet(node); } catch (e) { return null; }
      if (where === 'inner') p = type === 1 && localNameGet(node) === 'template' && namespaceGet(node) === NS ? null : [node, null, null];
      else if (type !== 1) p = null;
      else if (where === 'outer') p = [parentGet(node), previousGet(node), nextGet(node)];
      else if (where === 'beforebegin') p = [parentGet(node), previousGet(node), node];
      else if (where === 'afterbegin') p = [node, null, firstGet(node)];
      else if (where === 'beforeend') p = [node, lastGet(node), null];
      else if (where === 'afterend') p = [parentGet(node), node, nextGet(node)];
      else p = null;
      return p === null || p[0] === null || isConnectedGet(p[0]) ? null : p;
    }
    function buildParsed(p) {
      var list = [], n, i;
      if (p === null) return;
      for (n = p[1] !== null ? nextGet(p[1]) : firstGet(p[0]); n !== null && n !== p[2]; n = nextGet(n))
        if (nodeTypeGet(n) === 1 && ownerDocumentGet(n) === document) append(list, n);
      for (i = 0; i < list.length; i++) upgradeTree(list[i]);
    }
    function parsingSetter(P, name, where) {
      var d = P ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(P, name) : undefined, set;
      if (!d || typeof d.set !== 'function') return;
      set = d.set;
      d.set = function (v) { var p = parsedPlace(this, where); REFLECT_APPLY(set, this, [v]); buildParsed(p); };
      OBJECT_DEFINE_PROPERTY(P, name, d);
    }
    function parsingHTMLUnsafe(P) {
      var f = P ? P.setHTMLUnsafe : undefined;
      if (typeof f === 'function') def(P, 'setHTMLUnsafe', { setHTMLUnsafe: function setHTMLUnsafe(html) {
        var p = parsedPlace(this, 'inner'), r = REFLECT_APPLY(f, this, arguments);
        buildParsed(p);
        return r;
      } }.setHTMLUnsafe);
    }
    var shadowPrototype = g.ShadowRoot ? g.ShadowRoot.prototype : null, insertAdjacentHTMLOriginal = g.Element.prototype.insertAdjacentHTML;
    parsingSetter(g.Element.prototype, 'innerHTML', 'inner');
    parsingSetter(shadowPrototype, 'innerHTML', 'inner');
    parsingSetter(g.Element.prototype, 'outerHTML', 'outer');
    parsingHTMLUnsafe(g.Element.prototype);
    parsingHTMLUnsafe(shadowPrototype);
    if (typeof insertAdjacentHTMLOriginal === 'function') def(g.Element.prototype, 'insertAdjacentHTML', { insertAdjacentHTML: function insertAdjacentHTML(position, text) {
      var p = parsedPlace(this, typeof position === 'string' ? STRING_TO_LOWER_CASE(position) : ''), r = REFLECT_APPLY(insertAdjacentHTMLOriginal, this, arguments);
      buildParsed(p);
      return r;
    } }.insertAdjacentHTML);
    // The document's parsed elements are upgraded when the page has been read, and a shadow root attached later is watched.
    var attach = g.Element && g.Element.prototype.attachShadow;
    if (attach) def(g.Element.prototype, 'attachShadow', function attachShadow(init) {
      var p = definitionOf(this);
      if (p !== undefined && p.noShadow)
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'attachShadow' on 'Element': attachShadow() is disabled by disabledFeatures static field.", 'NotSupportedError');
      checkRegistryOption(init, 'attachShadow', 'Element', 'ShadowRootInit');
      var root = REFLECT_APPLY(attach, this, arguments);
      watch(root);
      return root;
    });
    // The parser builds the elements of the definitions it has when it reads them; the rest are upgraded once it is done, which
    // also watches the shadow roots it made.
    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', function () { if (byName.size) upgradeTree(document); });
  })();
