// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Custom elements (https://html.spec.whatwg.org/multipage/custom-elements.html): definitions, upgrades of the elements in the
  // document and in shadow trees, creation by createElement and by `new`, and the connected, disconnected and attribute callbacks
  // (the last three from a MutationObserver whose records are delivered where the change's call ends).
  if (!g.customElements && typeof g.HTMLElement === 'function' && typeof document !== 'undefined') (function () {
    var Native = g.HTMLElement, NS = 'http://www.w3.org/1999/xhtml';
    var observed = new SAFE_WEAK_MAP(), live = new SAFE_WEAK_MAP(), touched = null;
    // Whether scripts are shown the members of scoped registries (new CustomElementRegistry() and the customElementRegistry
    // members); every other way in this file is the same without them, for only they make such a registry.
    var SCOPED = native.scopedRegistry();
    var MAP_GET_METHOD = SAFE_MAP.prototype.get;
    // What one registry keeps: its definitions by name (a table without a prototype, read at every createElement, and their
    // number) and by class, the promises of whenDefined, whether it is one a page made (scoped) and whether a define() of it
    // is reading its class, and, for a scoped one, the documents its nodes were connected in, in the order they came (by weak
    // references, so that a registry does not keep a frame's document alive).
    function registryState(scoped) {
      var byCtor = new SAFE_MAP();
      // Read at every construction, by a method of the map's own, which a page cannot replace and which costs no bound call.
      OBJECT_DEFINE_PROPERTY(byCtor, 'get', { __proto__: null, value: MAP_GET_METHOD });
      return { __proto__: null, byName: OBJECT_CREATE(null), count: 0, byCtor: byCtor, waiting: new SAFE_MAP(), scoped: scoped, running: false, object: null, operations: null, documents: [] };
    }
    // The states of the registries this window's prelude made, by their objects.
    var STATES = new SAFE_WEAK_MAP();
    // What the windows of one tree share: whether a scoped registry was made (then where its nodes are connected is noted),
    // whether one has a definition (then an element's registry is looked at even for a name the window's global one does not
    // define), and the registries that are running a class's constructor
    // (HTML's active custom element constructor map, kept as a stack of depth entries: the last one of a class is its value,
    // and putting one on and taking it off costs little for each element made).
    var AGENT = WEAK_MAP_GET(REGISTRY, REGISTRY);
    if (AGENT === undefined) {
      AGENT = { __proto__: null, made: false, scoped: false, depth: 0, classes: OBJECT_CREATE(null), operations: OBJECT_CREATE(null) };
      WEAK_MAP_SET(REGISTRY, REGISTRY, AGENT);
    }
    var globalState = registryState(false);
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
    // An element of a scoped registry keeps it; one of the global registry keeps nothing, and has its document's.  It is called
    // for a scoped registry only, which spares the global one's constructions a call.
    function keepRegistry(state, element) {
      native.setCustomRegistry(element, state.object);
    }
    // What HTMLElement's constructor does for the class newTarget with the definitions of one registry.
    function construct(state, newTarget) {
      var definition = newTarget ? state.byCtor.get(newTarget) : undefined, stack, element;
      if (!definition) throw new TypeError("Failed to construct 'HTMLElement': Illegal constructor");
      stack = WEAK_MAP_GET(CE_PRIVATE, definition).stack;
      if (stack.length) {
        element = stack[stack.length - 1];
        if (element === CONSTRUCTED) throw new TypeError("Failed to construct 'HTMLElement': This instance is already constructed");
        OBJECT_SET_PROTOTYPE_OF(element, newTarget.prototype);
        stack[stack.length - 1] = CONSTRUCTED;
        return element;
      }
      element = REFLECT_APPLY(createElementNS, document, [NS, definition.name]);
      OBJECT_SET_PROTOTYPE_OF(element, newTarget.prototype);
      hidden(element, '_ce', definition);
      native.setCustomState(element, true, WEAK_MAP_GET(CE_PRIVATE, definition).form, WEAK_MAP_GET(CE_PRIVATE, definition).noShadow);
      if (state.scoped) keepRegistry(state, element);
      return element;
    }
    // Runs a definition's class with its registry as the one the class belongs to until the constructor returns.  This
    // window's global registry, which its classes have anyway, is put on the stack only over another entry.
    function runConstructor(state, definition) {
      var ctor = definition.ctor, depth = AGENT.depth;
      if (depth === 0 && state === globalState) return new ctor();
      AGENT.classes[depth] = ctor;
      AGENT.operations[depth] = state.operations;
      AGENT.depth = depth + 1;
      try { return new ctor(); }
      finally {
        AGENT.classes[depth] = null;
        AGENT.operations[depth] = null;
        AGENT.depth = depth;
      }
    }
    // The operations of the registry that runs ctor's constructor now, or undefined when none does.
    function activeOperations(ctor) {
      var i;
      for (i = AGENT.depth - 1; i >= 0; i--) {
        if (AGENT.classes[i] === ctor) return AGENT.operations[i];
      }
      return undefined;
    }
    // A class that no registry is running belongs to the global registry of this HTMLElement's window.
    function HTMLElementCtor() {
      var operations = AGENT.depth !== 0 && new.target ? activeOperations(new.target) : undefined;
      if (operations !== undefined && operations !== globalState.operations) return operations.construct(new.target);
      return construct(globalState, new.target);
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
    function wrongResult(element, made, sync, owner) {
      var html = false, why = null, start = sync === null ? 'The result must ' : "Failed to execute '" + sync + "' on 'Document': The result must ";
      try { html = REFLECT_APPLY(nodeTypeOf, made, []) === 1 && REFLECT_APPLY(namespaceOf, made, []) === NS; } catch (ignored) { html = false; }
      if (!html) return new TypeError(start + 'implement HTMLElement interface');
      if (REFLECT_APPLY(hasAttributesOf, made, [])) why = 'not have attributes';
      else if (REFLECT_APPLY(hasChildNodesOf, made, [])) why = 'not have children';
      else if (REFLECT_APPLY(parentOf, made, []) !== null) why = 'not have a parent';
      else if (REFLECT_APPLY(documentOf, made, []) !== owner) why = 'be in the same document';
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
    function make(state, element, sync, owner) {
      var definition = state.byName[localNameGet(element)], p = WEAK_MAP_GET(CE_PRIVATE, definition), stack = p.stack, made, error, threw = false, wrong = false, prefix, failed;
      hidden(element, '_ce', definition);
      native.setCustomState(element, true, p.form, p.noShadow);
      REFLECT_DEFINE_PROPERTY(stack, stack.length, { __proto__: null, value: element, writable: true, enumerable: true, configurable: true });
      try { made = runConstructor(state, definition); } catch (e) { threw = true; error = e; }
      stack.length = stack.length - 1;
      if (!threw) { error = wrongResult(element, made, sync, owner); threw = wrong = error !== null; }
      if (!threw) { if (state.scoped) keepRegistry(state, made); return made; }
      if (sync !== null) report(error);
      prefix = REFLECT_APPLY(prefixOf, element, []);
      failed = REFLECT_APPLY(createElementNS, owner, [NS, prefix === null ? definition.name : prefix + ':' + definition.name]);
      hidden(failed, '_ce', FAILED);
      native.setCustomState(failed, false);
      OBJECT_SET_PROTOTYPE_OF(failed, UNKNOWN_PROTOTYPE);
      if (state.scoped) keepRegistry(state, failed);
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
    // What the page's parser asks as it reads a custom element (step 0: given is a name and the element is built from it, by
    // the definition of registry, the scoped registry of the place it goes, or of the global one when undefined; it is
    // undefined when the name is not defined; 1: the element's attributes are on; 2: it is in the tree).  Another window's
    // registry builds nothing here: its observer upgrades the element once it is in.
    function parsed(step, given, registry) {
      var initial, i, element, failure, state;
      if (step === 0) {
        state = registry === undefined ? globalState : WEAK_MAP_GET(STATES, registry);
        if (state === undefined || state.byName[given] === undefined) return undefined;
        element = REFLECT_APPLY(createElementNS, document, [NS, given]);
        if (state.scoped) keepRegistry(state, element);
        return make(state, element, null, document);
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
    function upgrade(state, element) {
      var definition = state.byName[localNameGet(element)], i, p, stack, initial;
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
        var made = runConstructor(state, definition);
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
      for (i = 0; sweep && i < roots.length; i++) {
        watch(roots[i]);
        if (AGENT.made && isConnectedGet(roots[i])) place(roots[i]);
      }
      return list;
    }
    function walk(root, visit) {
      var list, i;
      if (globalState.count === 0 && !AGENT.made) return;
      list = concerned(root, null, true);
      for (i = 0; i < list.length; i++) visit(list[i]);
    }
    // The operations of the registry an element or a shadow root has when that is a scoped one (of this window or another);
    // null otherwise.
    function scopedOf(node) {
      var chosen = native.customRegistry(node), operations;
      if (chosen === null || chosen === globalState.object) return null;
      operations = operationsOf(chosen);
      return operations === null || !operations.scoped ? null : operations;
    }
    // Notes the document a node of a scoped registry is connected in, where a later define() of the registry upgrades.
    function place(node) {
      var operations = scopedOf(node);
      if (operations !== null) operations.placed(ownerDocumentGet(node));
      return operations;
    }
    // A window that makes a node of a scoped registry watches its trees from then on, so that where the node is connected is
    // noted; another document of the node is watched by the registry's window.
    function join(node) {
      var operations = scopedOf(node), owner = ownerDocumentGet(node);
      if (operations === null) return;
      watchForScoped();
      if (owner !== document) operations.join(owner);
    }
    // The state of the registry an element has, when this window's prelude made that registry; undefined otherwise.
    function stateOf(element) {
      var registry = native.customRegistry(element);
      return registry === null ? undefined : WEAK_MAP_GET(STATES, registry);
    }
    // Upgrades an element by the definition of its own registry, of this window or of another; its registry is asked for only
    // where a definition can be.
    function upgradeByRegistry(e) {
      var chosen, operations;
      if (e._ce || (!AGENT.scoped && globalState.byName[localNameGet(e)] === undefined)) return;
      chosen = native.customRegistry(e);
      // This window's global registry, which most elements have, needs no search for its state.
      if (chosen === globalState.object) {
        upgrade(globalState, e);
        return;
      }
      operations = operationsOf(chosen);
      if (operations !== null) operations.tryUpgrade(e);
    }
    function upgradeTree(root) { walk(root, upgradeByRegistry); }
    // Upgrades an element by the definition of its registry when that is one of this window's.
    function upgradeOwn(e) {
      var name, state;
      if (e._ce) return;
      name = localNameGet(e);
      if (!AGENT.scoped && globalState.byName[name] === undefined) return;
      state = stateOf(e);
      if (state !== undefined && state.byName[name] !== undefined) upgrade(state, e);
    }
    // Whether an element is built by one of this registry's definitions (an element of another window's registry may come by too).
    function ours(e) { return !!e._ce && !!WEAK_MAP_GET(CE_PRIVATE, e._ce); }
    // Only the elements of this window's registries are upgraded: one with no browsing context (createHTMLDocument, DOMParser)
    // has the null registry and another window's has its own, though a built element moved into it still hears of its connection.
    function connectedTree(root) {
      walk(root, function (e) {
        var operations;
        // An element of a scoped registry notes where it is connected and is upgraded by that registry, of any window.
        if (AGENT.made && isConnectedGet(e)) {
          operations = place(e);
          if (operations !== null) operations.tryUpgrade(e);
        }
        upgradeOwn(e);
        if (ours(e)) { append(touched, e); if (isConnectedGet(e)) connect(e); }
      });
    }
    // A tree that a call moved to a document this observer did not watch when its nodes were put in: each scoped one there notes
    // that document, which is watched from now on.
    function movedAway(root) {
      walk(root, function (e) {
        var operations;
        if (!isConnectedGet(e)) return;
        operations = place(e);
        if (operations === null) return;
        watchDocument(ownerDocumentGet(e));
        operations.tryUpgrade(e);
      });
    }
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
          // One of a scoped registry went to a document that may not be watched: where it is connected there is noted.
          if (AGENT.made && scopedOf(n) !== null) {
            watchDocument(recordNext(r));
            if (isConnectedGet(n)) place(n).tryUpgrade(n);
          }
          continue;
        }
        if (type === 'moved') { movedTree(target); continue; }
        // A form-associated element's form owner or disabledness may have changed: the record holds both as they were then.
        if (type === 'forms') { n = target; if (ours(n)) formNews(n, recordPrevious(r), recordNext(r) !== null, false); continue; }
        if (type === 'formreset') { if (ours(target)) callback(target, 'formResetCallback', []); continue; }
        // A copy or a parsed fragment a call made: its elements are built before the call returns.
        if (type === 'made') { upgradeTree(target); continue; }
        removed = recordRemoved(r);
        for (j = 0; j < listLength(removed); j++) {
          if (nodeTypeGet(removed[j]) !== 1) continue;
          disconnectedTree(removed[j]);
          if (AGENT.made && ownerDocumentGet(removed[j]) !== (nodeTypeGet(target) === 9 ? target : ownerDocumentGet(target))) movedAway(removed[j]);
        }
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
    // For the nodes of a scoped registry, which may be connected before any definition: the observer becomes the window's custom
    // elements' one (its records are delivered where the change's call ends) and watches the document.
    function watchForScoped() {
      if (watching) return;
      native.customAttributes(observer, filterNames);
      startWatching();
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
    function define(state, name, ctor, options) {
      var proto, callbacks = OBJECT_CREATE(null), names = ['connectedCallback', 'disconnectedCallback', 'connectedMoveCallback', 'adoptedCallback', 'attributeChangedCallback'], list, i, definition, found, grown = false, next, nextUnfiltered;
      var features, form, formNames = ['formAssociatedCallback', 'formResetCallback', 'formDisabledCallback', 'formStateRestoreCallback'];
      name = String(name);
      if (!native.isConstructor(ctor)) throw new TypeError("Failed to execute 'define' on 'CustomElementRegistry': The callback provided as parameter 2 is not a constructor.");
      if (!validName(name)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': \"" + name + '" is not a valid custom element name', 'SyntaxError');
      if (state.byName[name] !== undefined) throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': the name \"" + name + '" is defined already', 'NotSupportedError');
      if (MAP_HAS(state.byCtor, ctor)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': this class is defined under a name already", 'NotSupportedError');
      // A scoped registry has no customized built-in elements.
      if (state.scoped && options !== null && (typeof options === 'object' || typeof options === 'function') && options.extends !== undefined)
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': a scoped registry does not extend built-in elements", 'NotSupportedError');
      // Reading the class runs the page's getters, which may not define in this registry meanwhile.
      if (state.running) throw new SAFE_DOM_EXCEPTION("Failed to execute 'define' on 'CustomElementRegistry': element definition is running", 'NotSupportedError');
      state.running = true;
      try {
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
      } finally { state.running = false; }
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
      state.byName[name] = definition;
      state.count++;
      MAP_SET(state.byCtor, ctor, definition);
      if (state.scoped) AGENT.scoped = true;
      // A definition with form callbacks has the changes of its elements' forms recorded.
      if (form && (typeof callbacks.formAssociatedCallback === 'function' || typeof callbacks.formResetCallback === 'function' || typeof callbacks.formDisabledCallback === 'function')) native.customForms();
      startWatching();
      if (state.scoped) upgradePlaced(state, name);
      else {
        // The candidates are the elements of the name only; the shadow roots are met (and watched) by the first definition's walk and by the ones that add a name.
        found = concerned(document, name, !swept || grown);
        swept = true;
        for (i = 0; i < found.length; i++) {
          if (!found[i]._ce && stateOf(found[i]) === state) upgrade(state, found[i]);
        }
      }
      if (MAP_HAS(state.waiting, name)) { MAP_GET(state.waiting, name).resolve(ctor); MAP_DELETE(state.waiting, name); }
    }
    // The documents a scoped registry's nodes were connected in that are still alive, oldest first; the others are forgotten.
    function placedDocuments(state) {
      var list = state.documents, kept = [], documents = [], i, held;
      for (i = 0; i < list.length; i++) {
        held = WEAK_REF_DEREF(list[i]);
        if (held === undefined) continue;
        append(kept, list[i]);
        append(documents, held);
      }
      state.documents = kept;
      return documents;
    }
    // Adds a document to the end of a scoped registry's documents, unless it is one of them.
    function placed(state, owner) {
      var list = state.documents, i;
      for (i = 0; i < list.length; i++) if (WEAK_REF_DEREF(list[i]) === owner) return;
      append(list, new SAFE_WEAK_REF(owner));
    }
    // A scoped definition upgrades the elements of its registry in its documents, one document after another, each in
    // shadow-including tree order.
    function upgradePlaced(state, name) {
      var documents = placedDocuments(state), i, j, found;
      for (i = 0; i < documents.length; i++) {
        watchDocument(documents[i]);
        found = concerned(documents[i], name, true);
        for (j = 0; j < found.length; j++) {
          if (!found[j]._ce && stateOf(found[j]) === state) upgrade(state, found[j]);
        }
      }
    }
    // initialize(root): gives root and the elements of its tree with the null registry this registry, and upgrades those of them
    // that have it, connected or not.  The global registry takes only trees of the documents that have it.
    function initialize(state, root) {
      var type = nodeTypeGet(root), owner = type === 9 ? root : ownerDocumentGet(root), found, i;
      if (!state.scoped && (type === 9 || native.customRegistry(owner) !== state.object))
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'initialize' on 'CustomElementRegistry': the global registry initializes only its document's trees", 'NotSupportedError');
      // All are found before the first is upgraded, whose constructor may change the tree.
      found = native.registryInitialize(root, state.object);
      if (state.scoped) {
        if (isConnectedGet(root)) placed(state, owner);
        if (owner !== document) watchDocument(owner);
      }
      for (i = 0; i < found.length; i++) if (!found[i]._ce) upgrade(state, found[i]);
    }
    // The window has one global registry, and a page may make scoped ones.  An operation works on the registry it is called on,
    // of this window or of another, and refuses another value.
    class CustomElementRegistry {
      constructor() {
        // Scoped registries are shown only where every one of their members is.
        if (!SCOPED) throw illegalConstructor('CustomElementRegistry', new.target);
        publishRegistry(registryState(true), this);
        AGENT.made = true;
        watchForScoped();
      }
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
    // What the methods of one registry object, and the other parts of this file and of other windows, do with its state.
    function operationsFor(state) {
      return {
        __proto__: null,
        scoped: state.scoped,
        define: function (name, ctor, options) { define(state, name, ctor, options); },
        get: function (name) { var d = state.byName[String(name)]; return d ? d.ctor : undefined; },
        getName: function (ctor) { var d = MAP_GET(state.byCtor, ctor); return d ? d.name : null; },
        whenDefined: function (name) {
          var d, entry;
          name = String(name);
          if (!validName(name)) return PROMISE_REJECT(new SAFE_DOM_EXCEPTION("Failed to execute 'whenDefined' on 'CustomElementRegistry': \"" + name + '" is not a valid custom element name', 'SyntaxError'));
          d = state.byName[name];
          if (d) return PROMISE_RESOLVE(d.ctor);
          entry = MAP_GET(state.waiting, name);
          if (!entry) {
            entry = {};
            entry.promise = new SAFE_PROMISE(function (resolve) { entry.resolve = resolve; });
            MAP_SET(state.waiting, name, entry);
          }
          return entry.promise;
        },
        // Upgrades the elements of the tree that have this registry.  The global registry of a window has none in another
        // document (a template's contents are one).
        upgrade: function (root) {
          var type = nodeTypeGet(root);
          if (!state.scoped && (type === 9 ? root : ownerDocumentGet(root)) !== document) return;
          walk(root, function (e) { if (!e._ce && state.byName[localNameGet(e)] !== undefined && stateOf(e) === state) upgrade(state, e); });
        },
        construct: function (newTarget) { return construct(state, newTarget); },
        // Builds a just made element of this registry when it has a definition for it; else gives the element back.
        make: function (element, sync) {
          if (element._ce || namespaceGet(element) !== NS || state.byName[localNameGet(element)] === undefined) return element;
          return make(state, element, sync, REFLECT_APPLY(documentOf, element, []));
        },
        tryUpgrade: function (e) { upgrade(state, e); },
        initialize: function (root) { initialize(state, root); },
        join: function (owner) { watchDocument(owner); },
        placed: function (owner) { placed(state, owner); }
      };
    }
    // Makes object the registry of state: its methods find the state, and the DOM's nodes name it.
    function publishRegistry(state, object) {
      state.object = object;
      state.operations = operationsFor(state);
      WEAK_MAP_SET(REGISTRY, object, { __proto__: null, customElements: state.operations });
      WEAK_MAP_SET(STATES, object, state);
    }
    def(CustomElementRegistry.prototype, 'define', { define(name, constructor) { var operations = registryOf(this); needs(2, arguments.length, 'define'); operations.define(name, constructor, arguments[2]); } }.define);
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
    if (SCOPED) def(CustomElementRegistry.prototype, 'initialize', { initialize(root) { var operations = registryOf(this); needs(1, arguments.length, 'initialize'); operations.initialize(root); } }.initialize);
    tag(CustomElementRegistry, 'CustomElementRegistry');
    def(g, 'CustomElementRegistry', CustomElementRegistry);
    var registry = OBJECT_CREATE(CustomElementRegistry.prototype);
    publishRegistry(globalState, registry);
    windowValue('customElements', registry);
    native.windowRegistry(registry);
    // customElementRegistry of the documents, the elements and the shadow roots.
    function registryGetter(P) {
      OBJECT_DEFINE_PROPERTY(P, 'customElementRegistry', { __proto__: null, get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get customElementRegistry() { return native.customRegistry(this); } }, 'customElementRegistry').get, set: undefined, enumerable: true, configurable: true });
    }
    // Without scoped registries, the template element does not show its shadow root's registry either.
    if (!SCOPED && g.HTMLTemplateElement) delete g.HTMLTemplateElement.prototype.shadowRootCustomElementRegistry;
    if (SCOPED) {
      registryGetter(g.Document.prototype);
      registryGetter(g.Element.prototype);
      if (g.ShadowRoot) registryGetter(g.ShadowRoot.prototype);
    }
    // The nullable CustomElementRegistry member of a dictionary argument (ShadowRootInit / ElementCreationOptions), checked
    // and given back; undefined when the argument has none.
    function registryOption(options, method, iface, dict) {
      var value;
      if (options === null || options === undefined || (typeof options !== 'object' && typeof options !== 'function')) return undefined;
      value = options.customElementRegistry;
      if (value !== undefined && value !== null && operationsOf(value) === null)
        throw new SAFE_TYPE_ERROR("Failed to execute '" + method + "' on '" + iface + "': Failed to read the 'customElementRegistry' property from '" + dict + "': Failed to convert value to 'CustomElementRegistry'.");
      return value;
    }
    // Refuses a registry that is neither a scoped one nor the document's own, which is another window's global one.
    function refuseForeign(value, documentRegistry, method, iface) {
      if (value !== null && value !== documentRegistry && !operationsOf(value).scoped)
        throw new SAFE_DOM_EXCEPTION("Failed to execute '" + method + "' on '" + iface + "': the registry is the global registry of another document", 'NotSupportedError');
    }
    // createElement and createElementNS (named by method) of a document given an options object, when scoped registries are
    // shown: the element has the registry the options name, or the document's, and is built by that registry's definition.
    function createWithOptions(doc, original, args, options, method) {
      var is = options.is, value = registryOption(options, method, 'Document', 'ElementCreationOptions');
      var documentRegistry, element, chosen, operations;
      if (value !== undefined && is !== undefined)
        throw new SAFE_DOM_EXCEPTION("Failed to execute '" + method + "' on 'Document': an element cannot take both 'is' and 'customElementRegistry'", 'NotSupportedError');
      documentRegistry = native.customRegistry(doc);
      if (value !== undefined) refuseForeign(value, documentRegistry, method, 'Document');
      element = REFLECT_APPLY(original, doc, args);
      chosen = value === undefined ? documentRegistry : value;
      if (chosen !== documentRegistry) native.setCustomRegistry(element, chosen);
      if (AGENT.made) join(element);
      operations = chosen === null ? null : operationsOf(chosen);
      if (operations === null || (value === undefined && doc !== document && !operations.scoped)) return element;
      return operations.make(element, method);
    }
    // createElement and createElementNS of this document build a defined custom element as they make it.  They stay operations of
    // Document.prototype, as the platform's are, and not members of the document itself.
    var createElementOriginal = createElement, createElementNSOriginal = createElementNS;
    // What createElement and createElementNS (named by method) do with an element of another document than this one: only a
    // scoped registry of that document builds it.
    function builtElsewhere(doc, element, method) {
      var chosen = native.customRegistry(doc), operations = chosen === null ? null : operationsOf(chosen);
      if (operations === null || !operations.scoped) return element;
      operations.join(doc);
      return operations.make(element, method);
    }
    def(g.Document.prototype, 'createElement', function createElement(localName) {
      var element, options;
      // A call without an options argument, which most are, has nothing of it to look at.
      if (arguments.length >= 2) {
        options = arguments[1];
        if (SCOPED && options !== null && (typeof options === 'object' || typeof options === 'function'))
          return createWithOptions(this, createElementOriginal, arguments, options, 'createElement');
        registryOption(options, 'createElement', 'Document', 'ElementCreationOptions');
      }
      element = REFLECT_APPLY(createElementOriginal, this, arguments);
      if (this === document) {
        if (element && globalState.byName[localNameGet(element)] !== undefined && namespaceGet(element) === NS && !element._ce) return make(globalState, element, 'createElement', document);
      } else if (SCOPED) return builtElsewhere(this, element, 'createElement');
      return element;
    });
    def(g.Document.prototype, 'createElementNS', function createElementNS(ns, name) {
      var element, options;
      // A call without an options argument, which most are, has nothing of it to look at.
      if (arguments.length >= 3) {
        options = arguments[2];
        if (SCOPED && options !== null && (typeof options === 'object' || typeof options === 'function'))
          return createWithOptions(this, createElementNSOriginal, arguments, options, 'createElementNS');
        registryOption(options, 'createElementNS', 'Document', 'ElementCreationOptions');
      }
      element = REFLECT_APPLY(createElementNSOriginal, this, arguments);
      if (this === document) {
        if (element && ns === NS && globalState.byName[localNameGet(element)] !== undefined && !element._ce) return make(globalState, element, 'createElementNS', document);
      } else if (SCOPED) return builtElsewhere(this, element, 'createElementNS');
      return element;
    });
    // importNode of this document builds its custom elements before it returns, in tree order (a template's content stamped into the page).
    var importDescriptor = g.Document && Object.getOwnPropertyDescriptor(g.Document.prototype, 'importNode');
    if (importDescriptor && typeof importDescriptor.value === 'function') {
      var importNodeOriginal = importDescriptor.value;
      importDescriptor.value = { importNode: function importNode(node) {
        var options, value, selfOnly, imported;
        // Where scoped registries are shown, an options object's members are read here; a boolean goes to the native as it is.
        if (SCOPED && arguments.length >= 2 && arguments[1] !== null && (typeof arguments[1] === 'object' || typeof arguments[1] === 'function')) {
          options = arguments[1];
          selfOnly = !!options.selfOnly;
          value = registryOption(options, 'importNode', 'Document', 'ImportNodeOptions');
          if (value === null)
            throw new SAFE_TYPE_ERROR("Failed to execute 'importNode' on 'Document': Failed to read the 'customElementRegistry' property from 'ImportNodeOptions': Failed to convert value to 'CustomElementRegistry'.");
          if (value !== undefined) refuseForeign(value, native.customRegistry(this), 'importNode', 'Document');
          imported = native.importNode(this, node, !selfOnly, value);
        } else imported = REFLECT_APPLY(importNodeOriginal, this, arguments);
        // The copy's elements are built in this document, and in another one when a scoped registry may build them.
        if (imported && (globalState.count !== 0 || AGENT.scoped) && (this === document || AGENT.scoped)) upgradeTree(imported);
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
      if (globalState.count === 0 && !AGENT.scoped) return null;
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
      var value = registryOption(init, 'attachShadow', 'Element', 'ShadowRootInit'), documentRegistry, had = false, root;
      // A shadow root has its document's registry, not its host's; a registry that is given replaces it, but not on a
      // declarative shadow root, which the call takes as it is.
      if (SCOPED && value !== undefined) {
        documentRegistry = native.customRegistry(REFLECT_APPLY(documentOf, this, []));
        refuseForeign(value, documentRegistry, 'attachShadow', 'Element');
        had = native.hasShadow(this);
      }
      root = REFLECT_APPLY(attach, this, arguments);
      if (SCOPED && value !== undefined && !had && value !== documentRegistry) native.setCustomRegistry(root, value);
      if (AGENT.made) join(root);
      watch(root);
      if (AGENT.made && isConnectedGet(root)) place(root);
      return root;
    });
    // The parser builds the elements of the definitions it has when it reads them; the rest are upgraded once it is done, which
    // also watches the shadow roots it made.
    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', function () { if (globalState.count !== 0 || AGENT.scoped) upgradeTree(document); });
  })();
