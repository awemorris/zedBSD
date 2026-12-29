// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The implementation of the policy side of Trusted Types (TrustedTypePolicyFactory, TrustedTypePolicy and the
  // three trusted values' toString and toJSON): one object of functions by interface and member, each taking the
  // receiver first.  The values themselves are objects of the engine (host.make), which keeps their strings; the
  // policies and the factory have records in a WeakMap, which the page never sees.  The source names no global (the
  // page may have replaced them) and calls no method of a built-in prototype (the page may have changed them): the
  // engine's functions come in with host.
  var call = host.call;
  var apply = host.apply;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var records = host.registry(new host.WeakMap());

  // The kinds of trusted values, as the engine numbers them.
  var HTML = 1;
  var SCRIPT = 2;
  var SCRIPT_URL = 3;

  // The most policies one document makes.
  var MOST_POLICIES = 1024;

  // The factory, the names of the policies made, how many there are, its default policy and the two
  // empty values, each made the first time it is asked for.
  var factory = null;
  var names = { __proto__: null };
  var count = 0;
  var defaultPolicy = null;
  var emptyHTML = null;
  var emptyScript = null;

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  // The record of a receiver of the kind, or a TypeError.
  function need(receiver, kind) {
    var record = call(weakMapGet, records, receiver);
    if (record === undefined || record.kind !== kind) throw new TypeError('Illegal invocation');
    return record;
  }

  // A new platform object of an interface of the group, with its record.
  function make(name, record) {
    var object = create(host.prototype(name));
    call(weakMapSet, records, object, record);
    host.brand(object, name);
    return object;
  }

  function arity(given, needed, method, type) {
    if (given < needed) {
      throw new TypeError(`Failed to execute '${method}' on '${type}': ${needed} argument required, but only ${given} present.`);
    }
  }

  // One member of the options of createPolicy: a function, or undefined.
  function callback(options, member) {
    if (options === undefined || options === null) return undefined;
    var given = options[member];
    if (given !== undefined && typeof given !== 'function') {
      throw new TypeError(`Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Failed to read the '${member}' property from 'TrustedTypePolicyOptions': The given value is not a function.`);
    }
    return given;
  }

  // What a callback of a policy gives for the input: the callback is called with no this.
  function run(callbackFunction, input, rest) {
    var list = { __proto__: null, length: 1, 0: input };
    var index;
    for (index = 0; index < rest.length; index++) list[list.length++] = rest[index];
    return apply(callbackFunction, undefined, list);
  }

  // The body of createHTML, createScript and createScriptURL: given is the call's arguments, the receiver first.
  function create_value(given, kind, method, member) {
    var record = need(given[0], 'policy');
    arity(given.length - 1, 1, method, 'TrustedTypePolicy');
    var input = `${given[1]}`;
    var callbackFunction = record[member];
    if (callbackFunction === undefined) {
      throw new TypeError(`Failed to execute '${method}' on 'TrustedTypePolicy': Policy ${record.name}'s TrustedTypePolicyOptions did not specify a '${member}' member.`);
    }

    var rest = { __proto__: null, length: given.length - 2 };
    var index;
    for (index = 2; index < given.length; index++) rest[index - 2] = given[index];
    var made = run(callbackFunction, input, rest);
    if (made === undefined || made === null) return host.make(kind, '');
    return host.make(kind, `${made}`);
  }

  // Keeps the default policy for the engine's sinks: a function of the kind, the input and the sink's name that gives
  // undefined when the policy has no callback of the kind, null when the callback gave nothing, and else the string.
  function keepDefault(record) {
    host.setDefault(function (kind, input, sink) {
      var callbackFunction = kind === HTML ? record.createHTML : kind === SCRIPT ? record.createScript : record.createScriptURL;
      if (callbackFunction === undefined) return undefined;
      var type = kind === HTML ? 'TrustedHTML' : kind === SCRIPT ? 'TrustedScript' : 'TrustedScriptURL';
      var made = run(callbackFunction, input, { __proto__: null, length: 2, 0: type, 1: sink });
      if (made === undefined || made === null) return null;
      return `${made}`;
    });
  }

  function createPolicy(receiver, name, options) {
    var record = need(receiver, 'factory');
    arity(arguments.length - 1, 1, 'createPolicy', 'TrustedTypePolicyFactory');
    var policyName = `${name}`;
    if (options !== undefined && options !== null && !isObject(options)) {
      throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': The provided value is not of type 'TrustedTypePolicyOptions'.");
    }
    var createHTML = callback(options, 'createHTML');
    var createScript = callback(options, 'createScript');
    var createScriptURL = callback(options, 'createScriptURL');

    var key = `$${policyName}`;
    var duplicate = names[key] !== undefined;
    var prefix = "Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': ";
    if (!host.allowPolicy(policyName, duplicate)) {
      if (duplicate) throw new TypeError(`${prefix}Policy with name "${policyName}" already exists.`);
      throw new TypeError(`${prefix}Policy "${policyName}" disallowed.`);
    }
    if (policyName === 'default' && defaultPolicy !== null) {
      throw new TypeError(`${prefix}Policy with name "default" already exists.`);
    }
    if (count >= MOST_POLICIES) throw new TypeError(`${prefix}Too many policies.`);

    var policy = {
      __proto__: null, kind: 'policy', name: policyName,
      createHTML: createHTML, createScript: createScript, createScriptURL: createScriptURL
    };
    var object = make('TrustedTypePolicy', policy);
    names[key] = true;
    count++;
    if (policyName === 'default') {
      defaultPolicy = object;
      keepDefault(policy);
    }
    return object;
  }

  // The factory, made the first time.
  function theFactory() {
    if (factory === null) factory = make('TrustedTypePolicyFactory', { __proto__: null, kind: 'factory' });
    return factory;
  }

  // Whether a value is a trusted value of the kind, for isHTML and the like.
  function isValue(given, kind, method) {
    need(given[0], 'factory');
    arity(given.length - 1, 1, method, 'TrustedTypePolicyFactory');
    return host.text(given[1], kind) !== undefined;
  }

  function optional(value) {
    return value === undefined || value === null ? '' : `${value}`;
  }

  // The string of a value's receiver, or a TypeError for a receiver that is none of its kind.
  function textOf(receiver, kind) {
    var text = host.text(receiver, kind);
    if (text === undefined) throw new TypeError('Illegal invocation');
    return text;
  }

  function value(kind) {
    return {
      __proto__: null,
      toString: function (receiver) { return textOf(receiver, kind); },
      toJSON: function (receiver) { return textOf(receiver, kind); }
    };
  }

  return {
    __proto__: null,
    __factory: theFactory,
    TrustedTypePolicyFactory: {
      __proto__: null,
      get_emptyHTML: function (receiver) {
        need(receiver, 'factory');
        if (emptyHTML === null) emptyHTML = host.make(HTML, '');
        return emptyHTML;
      },
      get_emptyScript: function (receiver) {
        need(receiver, 'factory');
        if (emptyScript === null) emptyScript = host.make(SCRIPT, '');
        return emptyScript;
      },
      get_defaultPolicy: function (receiver) {
        need(receiver, 'factory');
        return defaultPolicy;
      },
      createPolicy: createPolicy,
      getAttributeType: function (receiver, tagName, attribute, elementNs, attrNs) {
        need(receiver, 'factory');
        arity(arguments.length - 1, 2, 'getAttributeType', 'TrustedTypePolicyFactory');
        var tag = host.lower(`${tagName}`);
        var name = host.lower(`${attribute}`);
        return host.attributeType(tag, name, optional(elementNs), optional(attrNs));
      },
      getPropertyType: function (receiver, tagName, property, elementNs) {
        need(receiver, 'factory');
        arity(arguments.length - 1, 2, 'getPropertyType', 'TrustedTypePolicyFactory');
        var tag = host.lower(`${tagName}`);
        return host.propertyType(tag, `${property}`, optional(elementNs));
      },
      getTypeMapping: function (receiver) {
        need(receiver, 'factory');
        return host.typeMapping();
      },
      isHTML: function (receiver, object) { return isValue(arguments, HTML, 'isHTML'); },
      isScript: function (receiver, object) { return isValue(arguments, SCRIPT, 'isScript'); },
      isScriptURL: function (receiver, object) { return isValue(arguments, SCRIPT_URL, 'isScriptURL'); }
    },
    TrustedTypePolicy: {
      __proto__: null,
      get_name: function (receiver) { return need(receiver, 'policy').name; },
      createHTML: function () { return create_value(arguments, HTML, 'createHTML', 'createHTML'); },
      createScript: function () { return create_value(arguments, SCRIPT, 'createScript', 'createScript'); },
      createScriptURL: function () { return create_value(arguments, SCRIPT_URL, 'createScriptURL', 'createScriptURL'); }
    },
    TrustedHTML: value(HTML),
    TrustedScript: value(SCRIPT),
    TrustedScriptURL: value(SCRIPT_URL)
  };
})
