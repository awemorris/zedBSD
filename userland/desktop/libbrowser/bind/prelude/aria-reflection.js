// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ARIA element reflection: the ARIA attributes that name elements by ID, as the elements themselves
  (function () {
    if (typeof g.Element !== 'function' || typeof native.ariaElements !== 'function') return;
    var ELEMENT_SET_ATTRIBUTE = UNCURRY(g.Element.prototype.setAttribute), ELEMENT_REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var ARIA_FREEZE = Object.freeze;
    // The arrays each getter gave last, which it gives again while the elements are the same.
    var GIVEN = [];
    var NAMES = ['ariaActiveDescendantElement', 'ariaControlsElements', 'ariaDescribedByElements', 'ariaDetailsElements',
      'ariaErrorMessageElements', 'ariaFlowToElements', 'ariaLabelledByElements', 'ariaActionsElements'];
    var ATTRIBUTES = ['aria-activedescendant', 'aria-controls', 'aria-describedby', 'aria-details',
      'aria-errormessage', 'aria-flowto', 'aria-labelledby', 'aria-actions'];

    function cached(element, kind, list) {
      var given = GIVEN[kind], old = WEAK_MAP_GET(given, element), i;
      if (old !== undefined && old.length === list.length) {
        for (i = 0; i < list.length; i++) if (old[i] !== list[i]) break;
        if (i === list.length) return old;
      }
      ARIA_FREEZE(list);
      WEAK_MAP_SET(given, element, list);
      return list;
    }
    function set(element, kind, value) {
      var name = NAMES[kind], refused = "Failed to set the '" + name + "' property on 'Element': ", list, item;
      if (value === null || value === undefined) {
        native.ariaSetElements(element, kind, false);
        ELEMENT_REMOVE_ATTRIBUTE(element, ATTRIBUTES[kind]);
        return;
      }
      list = [element, kind, true];
      if (kind === 0) {
        if (!(value instanceof g.Element)) throw new SAFE_TYPE_ERROR(refused + 'Failed to convert value to \'Element\'.');
        list[list.length] = value;
      } else {
        if (typeof value !== 'object' && typeof value !== 'function') throw new SAFE_TYPE_ERROR(refused + 'The provided value cannot be converted to a sequence.');
        for (item of value) {
          if (!(item instanceof g.Element)) throw new SAFE_TYPE_ERROR(refused + 'Failed to convert value to \'Element\'.');
          list[list.length] = item;
        }
      }
      // The attribute is written first, as writing it drops the elements set before.
      ELEMENT_SET_ATTRIBUTE(element, ATTRIBUTES[kind], '');
      REFLECT_APPLY(native.ariaSetElements, undefined, list);
    }
    function install(kind) {
      GIVEN[kind] = new SAFE_WEAK_MAP();
      OBJECT_DEFINE_PROPERTY(g.Element.prototype, NAMES[kind], {
        __proto__: null,
        get: function () {
          var found = native.ariaElements(this, kind);
          return kind === 0 || found === null ? found : cached(this, kind, found);
        },
        set: function (value) { set(this, kind, value); },
        configurable: true, enumerable: true
      });
    }
    for (var kind = 0; kind < NAMES.length; kind++) install(kind);
  })();
