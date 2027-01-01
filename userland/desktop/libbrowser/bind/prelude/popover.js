// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Popover: the popover attribute and showPopover(), hidePopover(), togglePopover() (the top layer is a high z-index).
  // A popover shown moves the focus to its autofocus element (the page picks it: native.focus with 5, the popover's).
  // closePopovers(element) closes the auto and hint popovers element is not in, as what goes over them does (a dialog or a fullscreen element shown).
  var closePopovers = function (element) { };
  // activateInvoker(button) acts for a clicked button: the command it gives its commandfor element, or the popover it names.
  var activateInvoker = function (button) { };
  // popoverChanged(element) hides a shown popover whose popover attribute no longer says the kind it was shown as.
  var popoverChanged = function (element) { };
  // Assigned by dialog.js: carries out a button's command on a dialog (show-modal, close or request-close).
  var dialogCommand = function (dialog, command, source, value) { };
  // The ToggleEvent of a popover's or a dialog's change; a plain Event with the two states when the page has put something else
  // in its name.  One the source button made is composed.
  function toggleEvent(type, init) {
    var ev;
    init.composed = !!init.source;
    try {
      ev = new g.ToggleEvent(type, init);
      if (ev instanceof SAFE_EVENT) return ev;
    } catch (e) { }
    ev = new SAFE_EVENT(type, init);
    ev.oldState = init.oldState;
    ev.newState = init.newState;
    ev.source = init.source || null;
    return ev;
  }
  // The toggle event of an element's changes is queued: one for all the changes before it runs.
  var PENDING_TOGGLE = new SAFE_WEAK_MAP();
  function toggled(element, from, to, source) {
    var prev = WEAK_MAP_GET(PENDING_TOGGLE, element);
    if (prev) {
      from = prev.oldState;
      prev.cancelled = true;
    }
    var task = { __proto__: null, oldState: from, newState: to, source: source || null, cancelled: false };
    WEAK_MAP_SET(PENDING_TOGGLE, element, task);
    QUEUE_MICROTASK(function () {
      if (task.cancelled) return;
      if (WEAK_MAP_GET(PENDING_TOGGLE, element) === task) WEAK_MAP_DELETE(PENDING_TOGGLE, element);
      fireOwn(element, toggleEvent('toggle', { __proto__: null, oldState: task.oldState, newState: task.newState, source: task.source }), 'toggle');
    });
  }
  if (typeof g.HTMLElement === 'function' && typeof g.ShadowRoot === 'function' && !g.HTMLElement.prototype.showPopover) (function () {
    var HTML_NS = 'http://www.w3.org/1999/xhtml';
    var ELEMENT_GET_ATTRIBUTE = UNCURRY(g.Element.prototype.getAttribute);
    var ELEMENT_SET_ATTRIBUTE = UNCURRY(g.Element.prototype.setAttribute);
    var ELEMENT_REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var ELEMENT_HAS_ATTRIBUTE = UNCURRY(g.Element.prototype.hasAttribute);
    function kind(element) {
      var v = ELEMENT_GET_ATTRIBUTE(element, 'popover');
      if (v === null) return null;
      v = STRING_TO_LOWER_CASE(v);
      if (v === '' || v === 'auto') return 'auto';
      return v === 'hint' ? 'hint' : 'manual';
    }
    var HTML_FOCUS = UNCURRY(g.HTMLElement.prototype.focus);
    var NODE_ROOT = UNCURRY(g.Node.prototype.getRootNode);
    var ELEMENT_MATCHES = UNCURRY(g.Element.prototype.matches), ARRAY_SPLICE = UNCURRY(Array.prototype.splice);
    var ARRAY_INDEX_OF = UNCURRY(Array.prototype.indexOf);
    var BUTTON_FORM_DESC = g.HTMLButtonElement ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLButtonElement.prototype, 'form') : null;
    var BUTTON_FORM_GET = BUTTON_FORM_DESC && BUTTON_FORM_DESC.get ? UNCURRY(BUTTON_FORM_DESC.get) : null;
    var INPUT_FORM_DESC = g.HTMLInputElement ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLInputElement.prototype, 'form') : null;
    var INPUT_FORM_GET = INPUT_FORM_DESC && INPUT_FORM_DESC.get ? UNCURRY(INPUT_FORM_DESC.get) : null;
    var listed = [];     // the auto and hint popovers shown, in the order they were (one that left the document may be in it still)
    var CLOSE_OF = new SAFE_WEAK_MAP();   // the close watcher of an auto or hint popover shown
    var PREV_FOCUS = new SAFE_WEAK_MAP(); // what had the focus before an auto or hint popover was shown, which gets it back
    var SHOWN_KIND = new SAFE_WEAK_MAP(); // the kind a popover was shown as (an auto one shown in a hint is a hint)
    var ATTRIBUTE_KIND = new SAFE_WEAK_MAP(); // the kind its attribute said then
    var HIDING = new SAFE_WEAK_MAP();     // the popovers whose beforetoggle for being hidden is under way, and how many
    var hiding = 0;
    var showing = false;                  // a popover is being shown: none of its listeners may show another
    var hintParent = null;                // the auto popover the first of the hints shown is in: hiding it hides them (null: none)
    var pressedPopover = null;            // what the pointerdown under way was on, for light dismiss
    var TARGET_ELEM = new SAFE_WEAK_MAP(), COMMAND_ELEM = new SAFE_WEAK_MAP();
    var NODE_CONNECTED = UNCURRY(Object.getOwnPropertyDescriptor(g.Node.prototype, 'isConnected').get);
    var OWNER_DOCUMENT = UNCURRY(Object.getOwnPropertyDescriptor(g.Node.prototype, 'ownerDocument').get);
    var NAMESPACE_OF = UNCURRY(Object.getOwnPropertyDescriptor(g.Element.prototype, 'namespaceURI').get);
    function open(element) { return ELEMENT_MATCHES(element, ':popover-open'); }
    function need(element) {
      if (kind(element) === null) throw new SAFE_DOM_EXCEPTION('The element has no popover attribute.', 'NotSupportedError');
    }
    // Refuses to show an element that cannot be: one in no document or in another than doc (null: any), a modal dialog or a fullscreen one.
    function needShowable(element, doc) {
      var message = null;
      if (!NODE_CONNECTED(element)) message = 'The element is not connected.';
      else if (doc && OWNER_DOCUMENT(element) !== doc) message = 'The element was moved to another document.';
      else if (ELEMENT_MATCHES(element, ':modal')) message = 'The element is a modal dialog, or fullscreen.';
      else if (ELEMENT_MATCHES(element, ':fullscreen')) message = 'Invalid on fullscreen elements.';
      if (message !== null) throw new SAFE_DOM_EXCEPTION(message, 'InvalidStateError');
    }
    // Hides a popover; the focus in it goes back to where it was before when restore says so.
    function close(element, source, restore) {
      var previous, focused;
      if (!open(element)) return;
      // One hidden by a listener of its own event is hidden at once.
      if (!WEAK_MAP_GET(HIDING, element)) {
        WEAK_MAP_SET(HIDING, element, true);
        hiding++;
        try {
          fireOwn(element, toggleEvent('beforetoggle', { __proto__: null, oldState: 'open', newState: 'closed', source: source || null }), 'beforetoggle');
        } finally {
          hiding--;
          WEAK_MAP_DELETE(HIDING, element);
        }
        if (!open(element)) return;
      }
      unwatch(element);
      previous = WEAK_MAP_GET(PREV_FOCUS, element);
      WEAK_MAP_DELETE(PREV_FOCUS, element);
      focused = previous && restore ? native.focused() : null;
      native.setPopover(element, false);
      unlist(element);
      toggled(element, 'open', 'closed', source || null);
      if (focused && within(element, focused)) HTML_FOCUS(previous, { __proto__: null, preventScroll: true });
    }
    function unlist(element) {
      var index;
      for (index = listed.length - 1; index >= 0; index--)
        if (listed[index] === element || !open(listed[index])) ARRAY_SPLICE(listed, index, 1);
      closePopoverCount = listed.length;
      closeSync();
    }
    function unwatch(element) {
      var watcher = WEAK_MAP_GET(CLOSE_OF, element);
      if (watcher) {
        WEAK_MAP_DELETE(CLOSE_OF, element);
        closeDestroy(watcher);
      }
    }
    // A popover shown is one a close request hides.
    function watch(element) {
      WEAK_MAP_SET(CLOSE_OF, element, closeWatch(function () { return true; }, function () { hideWithSource(element, null); }, null,
          function () { return element.isConnected && open(element); }));
    }
    // The nearest open auto or hint popover around node in the flat tree, or null; and the one a button around it shows.
    function nearestOpen(node) {
      for (; node; node = closeFlatParent(node))
        if (NODE_KIND(node) === 1 && ARRAY_INDEX_OF(listed, node) >= 0 && open(node)) return node;
      return null;
    }
    function nearestShown(node) {
      var target;
      for (; node; node = closeFlatParent(node)) {
        if (NODE_KIND(node) !== 1 || !(ELEMENT_MATCHES(node, 'button') || ELEMENT_MATCHES(node, 'input'))) continue;
        target = targetOf(node);
        if (target && ARRAY_INDEX_OF(listed, target) >= 0 && open(target)) return target;
        target = ELEMENT_MATCHES(node, 'button') ? commandPopoverOf(node) : null;
        if (target && ARRAY_INDEX_OF(listed, target) >= 0 && open(target)) return target;
      }
      return null;
    }
    // The popover of the two that is shown the latest, which a press on a button of another popover is on.
    function pressedOn(node) {
      var inside = nearestOpen(node), shown = nearestShown(node);
      if (!inside) return shown;
      if (!shown) return inside;
      return ARRAY_INDEX_OF(listed, inside) > ARRAY_INDEX_OF(listed, shown) ? inside : shown;
    }
    // A press and a release on the same popover (or on none) close the popovers shown after it.
    lightDismissPopover = function (up, target) {
      var ancestor, pressed;
      unlist(null);
      if (!up) {
        pressedPopover = listed.length ? pressedOn(target) : null;
        return;
      }
      pressed = pressedPopover;
      pressedPopover = null;
      if (!listed.length) return;
      ancestor = pressedOn(target);
      if (ancestor !== pressed) return;
      closeUntil(ancestor);
    };
    // Whether element is popover, or in it in the flat tree (through the slots and the hosts of the shadow trees it is in).
    function within(popover, element) {
      for (; element; element = closeFlatParent(element))
        if (element === popover) return true;
      return false;
    }
    // Closes those of the popovers listed above the last one stop accepts that wanted accepts, the last first.
    function closeAbove(stop, wanted, restore) {
      var closing = [], index;
      unlist(null);
      for (index = listed.length - 1; index >= 0 && !stop(listed[index]); index--)
        if (wanted(listed[index])) closing[closing.length] = listed[index];
      for (index = 0; index < closing.length; index++) close(closing[index], null, restore);
    }
    function always() { return true; }
    function isHint(popover) { return WEAK_MAP_GET(SHOWN_KIND, popover) === 'hint'; }
    // Closes the popovers shown but endpoint and what it is in: over a hint, the auto popovers the hints are not in too.  The hints
    // are listed after every auto popover, as showing an auto one hides them.
    function closeUntil(endpoint) {
      closeAbove(function (popover) { return popover === endpoint; }, always, false);
      if (endpoint && isHint(endpoint))
        closeAbove(function (popover) { return popover === hintParent; }, function (popover) { return !isHint(popover); }, false);
    }
    // The last popover shown that element is in, or source is, or null.
    function topmostAround(element, source) {
      var index, stop = around(element, source);
      for (index = listed.length - 1; index >= 0; index--)
        if (open(listed[index]) && stop(listed[index])) return listed[index];
      return null;
    }
    closePopovers = function (element) { closeUntil(topmostAround(element, null)); };
    // The test of the popovers that stay when element is shown from source: those that either of them is in.
    function around(element, source) {
      return function (popover) { return within(popover, element) || (source && within(popover, source)); };
    }
    function showWithSource(element, source) {
      need(element);
      if (open(element)) return;
      needShowable(element, null);
      if (hiding) throw new SAFE_DOM_EXCEPTION('A popover is being hidden.', 'InvalidStateError');
      if (showing) throw new SAFE_DOM_EXCEPTION('Another popover is being shown.', 'InvalidStateError');
      showing = true;
      try { showAs(element, source); } finally { showing = false; }
    }
    // Shows a popover that may be shown: its event, what is hidden for it, then the popover with its place in the list and the focus.
    function showAs(element, source) {
      var type = kind(element), doc = OWNER_DOCUMENT(element), focused, first, shown;
      if (!fireOwn(element, toggleEvent('beforetoggle', { __proto__: null, oldState: 'closed', newState: 'open', source: source || null, cancelable: true }), 'beforetoggle')) return;
      // The listener of that event may have taken it away, or its attribute; so may those of what is hidden for it.
      need(element);
      if (kind(element) === type) needShowable(element, doc);
      if (type === 'auto') closeAbove(around(element, source), always, false);
      if (type === 'hint') closeAbove(around(element, source), isHint, false);
      if (kind(element) !== type) throw new SAFE_DOM_EXCEPTION('The popover attribute changed while the element was being shown.', 'InvalidStateError');
      needShowable(element, doc);
      focused = native.focused();
      native.setPopover(element, true, false, source || null);
      unwatch(element);
      unlist(element);
      // An auto popover shown in a hint is one of the hints, and the first hint is of the auto popover it is in.
      shown = listed.length && isHint(listed[listed.length - 1]) ? 'hint' : type;
      if (type === 'hint' && (!listed.length || !isHint(listed[listed.length - 1]))) hintParent = topmostAround(element, source);
      if (type === 'manual') shown = type;
      WEAK_MAP_SET(SHOWN_KIND, element, shown);
      WEAK_MAP_SET(ATTRIBUTE_KIND, element, type);
      first = listed.length === 0;
      if (type !== 'manual') {
        listed[listed.length] = element;
        closePopoverCount = listed.length;
        watch(element);
      }
      // A dialog takes the focus as it does when it is shown as one.
      native.focus(element, NAMESPACE_OF(element) === HTML_NS && ELEMENT_MATCHES(element, 'dialog') ? 4 : 5);
      toggled(element, 'closed', 'open', source || null);
      // The first popover shown gives the focus back when it is hidden, those shown over it do not.
      if (focused && first && type !== 'manual') WEAK_MAP_SET(PREV_FOCUS, element, focused);
      else WEAK_MAP_DELETE(PREV_FOCUS, element);
    }
    function hideWithSource(element, source) {
      need(element);
      if (open(element)) hideAs(element, source);
    }
    // Hides a shown popover: first those shown after it, but the hints only with a hint or with the auto popover they are in.
    function hideAs(element, source) {
      var place = ARRAY_INDEX_OF(listed, element), all;
      if (place >= 0) {
        all = isHint(element) || (hintParent !== null && ARRAY_INDEX_OF(listed, hintParent) >= place);
        closeAbove(function (popover) { return popover === element; }, function (popover) { return all || !isHint(popover); }, true);
      }
      close(element, source || null, true);
    }
    popoverChanged = function (element) {
      var type = WEAK_MAP_GET(ATTRIBUTE_KIND, element);
      if (type !== undefined && open(element) && kind(element) !== type) hideAs(element, null);
      // Without the attribute it is no popover: a toggle event under way is its last, and not joined with the next.
      if (kind(element) === null) WEAK_MAP_DELETE(PENDING_TOGGLE, element);
    };
    // The element an invoker's attribute (popovertarget, commandfor) names: the one a property set, or the one of that id.
    function associated(invoker, name, map) {
      var ref = WEAK_MAP_GET(map, invoker), id, root;
      id = ELEMENT_GET_ATTRIBUTE(invoker, name);
      // An element set as the target holds until the attribute it left empty is changed or removed.
      if (ref !== undefined && id === '') return ref && NODE_ROOT(ref) === NODE_ROOT(invoker) ? ref : null;
      if (ref !== undefined) WEAK_MAP_DELETE(map, invoker);
      if (id === null || id === '') return null;
      root = NODE_ROOT(invoker);
      return root && typeof root.getElementById === 'function' ? root.getElementById(id) : null;
    }
    function targetOf(invoker) { return associated(invoker, 'popovertarget', TARGET_ELEM); }
    function commandTargetOf(invoker) { return associated(invoker, 'commandfor', COMMAND_ELEM); }
    // The command a button's command attribute names: a custom one (--name) as written, a known one in lower case, else ''.
    function commandOf(invoker) {
      var v = ELEMENT_GET_ATTRIBUTE(invoker, 'command');
      if (v === null) return '';
      if (STRING_SLICE(v, 0, 2) === '--') return v;
      v = STRING_TO_LOWER_CASE(v);
      if (v === 'toggle-popover' || v === 'show-popover' || v === 'hide-popover') return v;
      return v === 'close' || v === 'request-close' || v === 'show-modal' ? v : '';
    }
    function popoverCommand(command) { return command === 'toggle-popover' || command === 'show-popover' || command === 'hide-popover'; }
    // The popover a command button shows or toggles, for light dismiss.
    function commandPopoverOf(invoker) {
      var command = commandOf(invoker);
      return command === 'toggle-popover' || command === 'show-popover' ? commandTargetOf(invoker) : null;
    }
    function commandEvent(command, source) {
      var init = { __proto__: null, command: command, source: source, cancelable: true, composed: true }, ev;
      try {
        ev = new g.CommandEvent('command', init);
        if (ev instanceof SAFE_EVENT) return ev;
      } catch (e) { }
      ev = new SAFE_EVENT('command', init);
      ev.command = command;
      ev.source = source;
      return ev;
    }
    // A button's command on its commandfor element: the command event, then (unless canceled, or the element was taken out) what
    // the command does.  A command an element cannot take fires nothing; what the element refuses afterwards is swallowed.
    function runCommand(button, target) {
      var command = commandOf(button), custom;
      if (command === '') return;
      custom = STRING_SLICE(command, 0, 2) === '--';
      if (!custom) {
        if (NAMESPACE_OF(target) !== HTML_NS) return;
        if (!popoverCommand(command) && !ELEMENT_MATCHES(target, 'dialog')) return;
      }
      if (!native.fire(target, commandEvent(command, button), 'command')) return;
      if (custom || !NODE_CONNECTED(target)) return;
      try {
        if (popoverCommand(command)) {
          if (open(target)) {
            if (command !== 'show-popover') hideWithSource(target, button);
          } else if (command !== 'hide-popover') {
            showWithSource(target, button);
          }
        } else {
          dialogCommand(target, command, button, ELEMENT_HAS_ATTRIBUTE(button, 'value') ? ELEMENT_GET_ATTRIBUTE(button, 'value') : undefined);
        }
      } catch (e) { }
    }
    function actionOf(invoker) {
      var v = ELEMENT_GET_ATTRIBUTE(invoker, 'popovertargetaction');
      if (v !== null) {
        v = STRING_TO_LOWER_CASE(v);
        if (v === 'show' || v === 'hide') return v;
      }
      return 'toggle';
    }
    // An element reference property (popoverTargetElement, commandForElement) kept by its attribute name, with an empty one.
    function installElementProp(proto, property, name, map, message) {
      OBJECT_DEFINE_PROPERTY(proto, property, {
        __proto__: null,
        get: function () { return associated(this, name, map); },
        set: function (v) {
          if (v === null || v === undefined) {
            WEAK_MAP_DELETE(map, this);
            ELEMENT_REMOVE_ATTRIBUTE(this, name);
          } else if (v instanceof g.Element) {
            ELEMENT_SET_ATTRIBUTE(this, name, '');
            WEAK_MAP_SET(map, this, v);
          } else {
            throw new SAFE_TYPE_ERROR(message);
          }
        },
        configurable: true, enumerable: true
      });
    }
    function installInvokerProps(proto) {
      if (!proto) return;
      installElementProp(proto, 'popoverTargetElement', 'popovertarget', TARGET_ELEM,
          "Failed to set the 'popoverTargetElement' property: value is not an Element.");
      OBJECT_DEFINE_PROPERTY(proto, 'popoverTargetAction', {
        __proto__: null,
        get: function () { return actionOf(this); },
        set: function (v) { ELEMENT_SET_ATTRIBUTE(this, 'popovertargetaction', SAFE_STRING(v)); },
        configurable: true, enumerable: true
      });
    }
    installInvokerProps(g.HTMLButtonElement && g.HTMLButtonElement.prototype);
    installInvokerProps(g.HTMLInputElement && g.HTMLInputElement.prototype);
    if (g.HTMLButtonElement) {
      installElementProp(g.HTMLButtonElement.prototype, 'commandForElement', 'commandfor', COMMAND_ELEM,
          "Failed to set the 'commandForElement' property on 'HTMLButtonElement': Failed to convert value to 'Element'.");
      OBJECT_DEFINE_PROPERTY(g.HTMLButtonElement.prototype, 'command', {
        __proto__: null,
        get: function () { return commandOf(this); },
        set: function (v) { ELEMENT_SET_ATTRIBUTE(this, 'command', SAFE_STRING(v)); },
        configurable: true, enumerable: true
      });
    }
    // The activation of a button after a click that was not canceled (the native calls it once, after the last listener): of an
    // enabled button that submits or resets no form, its commandfor element's command, else its popovertarget popover.
    activateInvoker = function (el) {
      var type = ELEMENT_GET_ATTRIBUTE(el, 'type'), form, target, action;
      if (ELEMENT_HAS_ATTRIBUTE(el, 'disabled') || ELEMENT_MATCHES(el, ':disabled')) return;
      type = type === null ? '' : STRING_TO_LOWER_CASE(type);
      if (ELEMENT_MATCHES(el, 'input') && type !== 'button' && type !== 'submit' && type !== 'reset' && type !== 'image') return;
      form = ELEMENT_MATCHES(el, 'input') ? INPUT_FORM_GET(el) : BUTTON_FORM_GET(el);
      if (type !== 'button' && form !== null) return;
      if (ELEMENT_MATCHES(el, 'button')) {
        target = commandTargetOf(el);
        if (target) {
          runCommand(el, target);
          return;
        }
      }
      target = targetOf(el);
      if (!target || kind(target) === null) return;
      action = actionOf(el);
      // What cannot be shown is not, silently.
      try {
        if (open(target) ? action !== 'show' : action !== 'hide') (open(target) ? hideWithSource : showWithSource)(target, el);
      } catch (e) { }
    };
    OBJECT_DEFINE_PROPERTY(g.HTMLElement.prototype, 'popover', {
      __proto__: null,
      get: function () { return kind(this); },
      set: function (v) { if (v === null || v === undefined) ELEMENT_REMOVE_ATTRIBUTE(this, 'popover'); else ELEMENT_SET_ATTRIBUTE(this, 'popover', SAFE_STRING(v)); },
      configurable: true, enumerable: true
    });
    def(g.HTMLElement.prototype, 'showPopover', function showPopover(options = undefined) {
      var src = options && typeof options === 'object' && options.source instanceof g.HTMLElement ? options.source : null;
      showWithSource(this, src);
    });
    def(g.HTMLElement.prototype, 'hidePopover', function hidePopover() {
      hideWithSource(this, null);
    });
    def(g.HTMLElement.prototype, 'togglePopover', function togglePopover(options = undefined) {
      var force, src = null, want;
      need(this);
      if (options !== undefined && options !== null && typeof options === 'object') {
        force = options.force;
        if (options.source instanceof g.HTMLElement) src = options.source;
      } else {
        force = options;
      }
      want = force === undefined ? !open(this) : !!force;
      if (!open(this)) needShowable(this, null);
      if (want) showWithSource(this, src); else hideWithSource(this, src);
      return open(this);
    });
  })();
