// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ElementInternals (https://html.spec.whatwg.org/multipage/custom-elements.html#element-internals): attachInternals, and the
  // value, validity, form, labels, shadow root and default ARIA of a custom element, the form-associated ones above all.
  (function () {
    if (typeof native.shared.definitionOf !== 'function') return;
    // What an ElementInternals object stands for, and what an element keeps whose internals were attached (its value and
    // message); the anchor is a descendant of the element, so the element keeping it is a cycle the collector takes.
    var INTERNALS = new SAFE_WEAK_MAP(), ATTACHED = new SAFE_WEAK_MAP();
    // The flags of a ValidityStateFlags, in the order they are read (ABC) and in the order of their bits (ValidityState's).
    var READ = ['badInput', 'customError', 'patternMismatch', 'rangeOverflow', 'rangeUnderflow', 'stepMismatch', 'tooLong', 'tooShort',
      'typeMismatch', 'valueMissing'];
    var BITS = { __proto__: null, valueMissing: 1, typeMismatch: 2, patternMismatch: 4, tooLong: 8, tooShort: 16, rangeUnderflow: 32,
      rangeOverflow: 64, stepMismatch: 128, badInput: 256, customError: 512 };
    // The reflected ARIA members that are strings, and those that are elements.
    var STRINGS = ['role', 'ariaAtomic', 'ariaAutoComplete', 'ariaBrailleLabel', 'ariaBrailleRoleDescription', 'ariaBusy', 'ariaChecked',
      'ariaColCount', 'ariaColIndex', 'ariaColIndexText', 'ariaColSpan', 'ariaCurrent', 'ariaDescription', 'ariaDisabled', 'ariaExpanded',
      'ariaHasPopup', 'ariaHidden', 'ariaInvalid', 'ariaKeyShortcuts', 'ariaLabel', 'ariaLevel', 'ariaLive', 'ariaModal',
      'ariaMultiLine', 'ariaMultiSelectable', 'ariaOrientation', 'ariaPlaceholder', 'ariaPosInSet', 'ariaPressed', 'ariaReadOnly',
      'ariaRelevant', 'ariaRequired', 'ariaRoleDescription', 'ariaRowCount', 'ariaRowIndex', 'ariaRowIndexText', 'ariaRowSpan',
      'ariaSelected', 'ariaSetSize', 'ariaSort', 'ariaValueMax', 'ariaValueMin', 'ariaValueNow', 'ariaValueText'];
    var ELEMENTS = ['ariaActiveDescendantElement', 'ariaControlsElements', 'ariaDescribedByElements', 'ariaDetailsElements',
      'ariaErrorMessageElements', 'ariaFlowToElements', 'ariaLabelledByElements', 'ariaActionsElements'];
    var WELL_FORMED = typeof String.prototype.toWellFormed === 'function' ? UNCURRY(String.prototype.toWellFormed) : null;
    var PARENT_NODE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'parentNode').get);
    var SHADOW_HOST = g.ShadowRoot ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.ShadowRoot.prototype, 'host').get) : null;
    var FREEZE = Object.freeze;
    function isHTMLElement(v) {
      try { return ELEMENT_NAMESPACE(v) === EDIT_NS_HTML; } catch (e) { return false; }
    }
    // Whether a node is the element or under it, through shadow roots.
    function within(node, element) {
      var parent;
      while (node !== null) {
        if (node === element) return true;
        parent = PARENT_NODE(node);
        if (parent === null && SHADOW_HOST !== null) {
          try { parent = SHADOW_HOST(node); } catch (e) { parent = null; }
        }
        node = parent;
      }
      return false;
    }
    // The state of an ElementInternals receiver.
    function stateOf(value) {
      var state = WEAK_MAP_GET(INTERNALS, value);
      if (state === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return state;
    }
    // The members of the form take a form-associated element only.
    function formOnly(state, what) {
      if (!state.definition.form)
        throw new SAFE_DOM_EXCEPTION('Failed to ' + what + ": The target element is not a form-associated custom element.", 'NotSupportedError');
      return state;
    }
    function read(value, name) {
      return formOnly(stateOf(value), "read the '" + name + "' property from 'ElementInternals'");
    }
    function call(value, given, needed, name) {
      var state = stateOf(value);
      if (given < needed)
        throw new SAFE_TYPE_ERROR("Failed to execute '" + name + "' on 'ElementInternals': " + needed + ' argument required, but only ' + given + ' present.');
      return formOnly(state, "execute '" + name + "' on 'ElementInternals'");
    }
    // A value of setFormValue: nothing (null or undefined), a File, a copy of a FormData's entries, or a USVString.
    function formValue(v) {
      var kept, text;
      if (v === null || v === undefined) return null;
      if (typeof v === 'symbol') throw contextTypeError("Failed to execute 'setFormValue' on 'ElementInternals': ", 'Cannot convert a Symbol value to a string');
      kept = native.shared.formValue(v);
      if (kept !== undefined) return kept;
      text = `${v}`;
      return WELL_FORMED === null ? text : WELL_FORMED(text);
    }
    function elementMember(value, name, member) {
      var list = [], item, refused = "Failed to set the '" + member + "' property on 'ElementInternals': ";
      if (value === null || value === undefined) return null;
      if (name === 'ariaActiveDescendantElement') {
        if (!(value instanceof g.Element)) throw new SAFE_TYPE_ERROR(refused + "Failed to convert value to 'Element'.");
        return value;
      }
      if (typeof value !== 'object' && typeof value !== 'function') throw new SAFE_TYPE_ERROR(refused + 'The provided value cannot be converted to a sequence.');
      for (item of value) {
        if (!(item instanceof g.Element)) throw new SAFE_TYPE_ERROR(refused + "Failed to convert value to 'Element'.");
        list[list.length] = item;
      }
      return FREEZE(list);
    }
    // The states a custom element's selectors read with :state() (https://html.spec.whatwg.org/multipage/custom-elements.html
    // #custom-state-pseudo-class): a set of strings, kept in a real Set whose methods are taken before the page's scripts run.
    var SET_CLEAR = UNCURRY(Set.prototype.clear), SET_VALUES = UNCURRY(Set.prototype.values), SET_ENTRIES = UNCURRY(Set.prototype.entries),
      STATE_INDEX_OF = UNCURRY(String.prototype.indexOf), STATES = new SAFE_WEAK_MAP();
    // The Set and element a CustomStateSet receiver stands for.
    function statesOf(value) {
      var state = WEAK_MAP_GET(STATES, value);
      if (state === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return state;
    }
    function statesArgument(value, given, name) {
      var state = statesOf(value);
      if (given < 1) throw new SAFE_TYPE_ERROR("Failed to execute '" + name + "' on 'CustomStateSet': 1 argument required, but only 0 present.");
      return state;
    }
    // The element keeps the names joined, each between U+0000 characters, for the selectors to read.  A name with U+0000 in it
    // can be no identifier, so it is left out.
    function publishStates(state) {
      var joined = '\0', any = false;
      SET_FOR_EACH(state.set, function (v) { if (STATE_INDEX_OF(v, '\0') < 0) { joined += v + '\0'; any = true; } });
      native.setCustomStates(state.element, any ? joined : '');
    }
    class CustomStateSet {
      constructor(token = undefined) {
        if (token !== KEY) throw illegalConstructor('CustomStateSet', new.target);
      }
      add(value) {
        var state = statesArgument(this, arguments.length, 'add'), text = `${value}`;
        if (!SET_HAS(state.set, text)) { SET_ADD(state.set, text); publishStates(state); }
        return this;
      }
      delete(value) {
        var state = statesArgument(this, arguments.length, 'delete'), removed = SET_DELETE(state.set, `${value}`);
        if (removed) publishStates(state);
        return removed;
      }
      has(value) { var state = statesArgument(this, arguments.length, 'has'); return SET_HAS(state.set, `${value}`); }
      clear() {
        var state = statesOf(this);
        if (SET_SIZE(state.set) === 0) return;
        SET_CLEAR(state.set);
        publishStates(state);
      }
      get size() { return SET_SIZE(statesOf(this).set); }
      entries() { return SET_ENTRIES(statesOf(this).set); }
      values() { return SET_VALUES(statesOf(this).set); }
      forEach(callbackFn, thisArg = undefined) {
        var state = statesArgument(this, arguments.length, 'forEach'), self = this;
        if (typeof callbackFn !== 'function')
          throw new SAFE_TYPE_ERROR("Failed to execute 'forEach' on 'CustomStateSet': The callback provided as parameter 1 is not a function.");
        SET_FOR_EACH(state.set, function (v) { REFLECT_APPLY(callbackFn, thisArg, [v, v, self]); });
      }
    }
    // keys and the iterator of a setlike are its values.
    def(CustomStateSet.prototype, 'keys', CustomStateSet.prototype.values);
    def(CustomStateSet.prototype, Symbol.iterator, CustomStateSet.prototype.values);
    tag(CustomStateSet, 'CustomStateSet');
    def(g, 'CustomStateSet', CustomStateSet);
    class ElementInternals {
      constructor(token = undefined) {
        if (token !== KEY) throw illegalConstructor('ElementInternals', new.target);
      }
      get shadowRoot() { return native.internalsShadow(stateOf(this).element); }
      get states() {
        var own = stateOf(this);
        if (own.states === null) {
          own.states = new CustomStateSet(KEY);
          WEAK_MAP_SET(STATES, own.states, { __proto__: null, set: new SAFE_SET(), element: own.element });
        }
        return own.states;
      }
      get form() { return native.internalsForm(read(this, 'form').element); }
      get labels() { return native.internalsLabels(read(this, 'labels').element); }
      get willValidate() { return native.shared.validation.willValidate(read(this, 'willValidate').element); }
      get validity() { return native.shared.validation.state(read(this, 'validity').element); }
      get validationMessage() { return native.shared.validation.message(read(this, 'validationMessage').element); }
      checkValidity() { return native.shared.validation.check(call(this, 0, 0, 'checkValidity').element); }
      reportValidity() { return native.shared.validation.report(call(this, 0, 0, 'reportValidity').element); }
      setFormValue(value, state = undefined) {
        var own = call(this, arguments.length, 1, 'setFormValue'), kept = formValue(value);
        if (arguments.length > 1) formValue(state);
        WEAK_MAP_GET(ATTACHED, own.element).value = kept;
      }
      setValidity(flags, message = undefined, anchor = undefined) {
        var own = call(this, arguments.length, 1, 'setValidity'), element = own.element, record, bits = 0, text, i,
          refused = "Failed to execute 'setValidity' on 'ElementInternals': ";
        if (flags !== null && flags !== undefined) {
          if (typeof flags !== 'object' && typeof flags !== 'function') throw new SAFE_TYPE_ERROR(refused + "The provided value is not of type 'ValidityStateFlags'.");
          for (i = 0; i < READ.length; i++) if (flags[READ[i]]) bits |= BITS[READ[i]];
        }
        text = message === undefined ? '' : `${message}`;
        if (anchor !== undefined && !isHTMLElement(anchor)) throw new SAFE_TYPE_ERROR(refused + "parameter 3 is not of type 'HTMLElement'.");
        if (bits !== 0 && text === '') throw new SAFE_TYPE_ERROR(refused + 'The second argument should not be empty if one or more flags in the first argument are true.');
        if (anchor !== undefined && !within(anchor, element))
          throw new SAFE_DOM_EXCEPTION(refused + 'The Element argument should be a shadow-including inclusive descendant of the target element.', 'NotFoundError');
        record = WEAK_MAP_GET(ATTACHED, element);
        record.message = bits === 0 ? '' : text;
        record.anchor = bits === 0 || anchor === undefined ? null : anchor;
        native.internalsFlags(element, bits);
      }
    }
    function defineString(name) {
      OBJECT_DEFINE_PROPERTY(ElementInternals.prototype, name, { __proto__: null,
        get: function () { var v = stateOf(this).aria[name]; return v === undefined ? null : v; },
        set: function (v) { stateOf(this).aria[name] = v === null || v === undefined ? null : `${v}`; },
        configurable: true, enumerable: true
      });
    }
    function defineElement(name) {
      OBJECT_DEFINE_PROPERTY(ElementInternals.prototype, name, { __proto__: null,
        get: function () { var v = stateOf(this).aria[name]; return v === undefined ? null : v; },
        set: function (v) { stateOf(this).aria[name] = elementMember(v, name, name); },
        configurable: true, enumerable: true
      });
    }
    var i;
    for (i = 0; i < STRINGS.length; i++) defineString(STRINGS[i]);
    for (i = 0; i < ELEMENTS.length; i++) defineElement(ELEMENTS[i]);
    tag(ElementInternals, 'ElementInternals');
    def(g, 'ElementInternals', ElementInternals);
    def(g.HTMLElement.prototype, 'attachInternals', { attachInternals() {
      var definition, internals, refused = "Failed to execute 'attachInternals' on 'HTMLElement': ";
      if (!isHTMLElement(this)) throw new SAFE_TYPE_ERROR('Illegal invocation');
      definition = native.shared.definitionOf(this);
      if (definition === undefined) throw new SAFE_DOM_EXCEPTION(refused + 'Unable to attach ElementInternals to non-custom elements.', 'NotSupportedError');
      if (definition.noInternals) throw new SAFE_DOM_EXCEPTION(refused + 'ElementInternals is disabled by disabledFeature static field.', 'NotSupportedError');
      if (WEAK_MAP_GET(ATTACHED, this) !== undefined) throw new SAFE_DOM_EXCEPTION(refused + 'ElementInternals for the specified element was already attached.', 'NotSupportedError');
      internals = new ElementInternals(KEY);
      WEAK_MAP_SET(INTERNALS, internals, { __proto__: null, element: this, definition: definition, aria: OBJECT_CREATE(null), states: null });
      WEAK_MAP_SET(ATTACHED, this, { __proto__: null, value: null, message: '', anchor: null });
      return internals;
    } }.attachInternals);
    // What the entry list of a form and the validation ask of a custom element (undefined: it is no form-associated one).
    native.shared.formEntries = function (element) {
      var definition = native.shared.definitionOf(element), record;
      if (definition === undefined || !definition.form) return undefined;
      record = WEAK_MAP_GET(ATTACHED, element);
      return record === undefined ? null : record.value;
    };
    native.shared.customValidity = function (element) { return WEAK_MAP_GET(ATTACHED, element); };
  })();
