// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // Web Audio: BaseAudioContext, OfflineAudioContext, AudioNode and its nodes over the engine's graph, which the
  // natives of bind/web-audio.c reach.  What a page sees is this group's object; its values are in a record in a
  // WeakMap, which the page never sees, and the record holds the handle of the engine's context or node.  A node's
  // record holds its context's record, and a context's holds its destination only: a node the page lets go goes with
  // its wrapper, as far as nothing in the graph keeps it.  The records are in one WeakMap for all the frames of a
  // page, so a node of one frame's context connects in a call another's interface makes.  The source names no global
  // and calls no method of a built-in prototype: the handlers and the events come in with host.support().
  var call = host.call;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var records = host.registry(new host.WeakMap());
  var support = host.support();

  // The kinds of nodes host.nodeOpen makes.
  var GAIN = 0;
  var CONSTANT = 1;

  // The values of ChannelCountMode and ChannelInterpretation, with the numbers the graph has for them.
  var MODES = { __proto__: null, 'max': 0, 'clamped-max': 1, 'explicit': 2 };
  var INTERPRETATIONS = { __proto__: null, 'speakers': 0, 'discrete': 1 };

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  // The record of a receiver that is of a kind, or a TypeError.
  function need(receiver, kind) {
    var record = call(weakMapGet, records, receiver);
    if (record === undefined || record.kind !== kind || support === undefined) throw new TypeError('Illegal invocation');
    return record;
  }

  // The record of a receiver that is a BaseAudioContext of the offline kind.
  function needOffline(receiver) {
    var context = need(receiver, 'context');
    if (!context.offline) throw new TypeError('Illegal invocation');
    return context;
  }

  // The record of a receiver that is a context's destination.
  function needDestination(receiver) {
    var node = need(receiver, 'node');
    if (node.type !== 'destination') throw new TypeError('Illegal invocation');
    return node;
  }

  // A float of WebIDL: a finite number, rounded to single precision.
  function floatOf(value, told) {
    var number = +value;
    var single;
    if (number - number !== 0) throw new TypeError(`${told}The provided float value is non-finite.`);
    single = host.single(number);
    if (single - single !== 0) throw new TypeError(`${told}The provided float value is non-finite.`);
    return single;
  }

  // A value of one of the enumerations (the values of a table), or a TypeError.
  function enumOf(value, table, name, told) {
    var text = `${value}`;
    if (table[text] === undefined)
      throw new TypeError(`${told}The provided value '${text}' is not a valid enum value of type ${name}.`);
    return text;
  }

  // Gives a new object of an interface its record and makes it an event target.
  function keep(object, name, record) {
    host.eventTarget(object);
    call(weakMapSet, records, object, record);
    host.brand(object, name);
  }

  // The record of a new node's object, over its handle, with the settings every node starts with.
  function keepNode(object, name, context, handle, type, inputs, outputs) {
    var node = {
      __proto__: null,
      kind: 'node',
      type: type,
      handle: handle,
      object: object,
      context: context,
      inputs: inputs,
      outputs: outputs,
      count: 2,
      mode: 'max',
      how: 'speakers'
    };
    keep(object, name, node);
    return node;
  }

  // Gives a node its channelCount, channelCountMode and channelInterpretation, as a setter or its options ask.
  function setChannels(node, count, mode, how, told) {
    if (node.type === 'destination' && node.context.offline && count !== node.count)
      throw host.domException('InvalidStateError', `${told}The channel count of an offline destination cannot be changed.`);
    if (host.nodeChannels(node.handle, count, MODES[mode], INTERPRETATIONS[how]) !== 0)
      throw host.domException('NotSupportedError', `${told}The channel count provided (${count}) is outside the range [1, 32].`);
    node.count = count;
    node.mode = mode;
    node.how = how;
  }

  // The members of AudioNodeOptions, read in the order of their names.
  function nodeOptions(value, told) {
    var made = { __proto__: null, count: undefined, mode: undefined, how: undefined };
    var member;
    if (value === undefined || value === null) return made;
    member = value.channelCount;
    if (member !== undefined) made.count = member >>> 0;
    member = value.channelCountMode;
    if (member !== undefined) made.mode = enumOf(member, MODES, 'ChannelCountMode', told);
    member = value.channelInterpretation;
    if (member !== undefined) made.how = enumOf(member, INTERPRETATIONS, 'ChannelInterpretation', told);
    return made;
  }

  // A float member of a node's options, or undefined when the options do not give it.
  function floatMember(value, name, told) {
    var member;
    if (value === undefined || value === null) return undefined;
    member = value[name];
    if (member === undefined) return undefined;
    return floatOf(member, `${told}Failed to read the '${name}' property: `);
  }

  // Gives a node the settings its options name.
  function applyOptions(node, options, told) {
    var count = options.count === undefined ? node.count : options.count;
    var mode = options.mode === undefined ? node.mode : options.mode;
    var how = options.how === undefined ? node.how : options.how;
    if (options.count !== undefined || options.mode !== undefined || options.how !== undefined)
      setChannels(node, count, mode, how, told);
  }

  // Makes a gain node's object out of one that has its prototype.
  function openGain(object, context) {
    return keepNode(object, 'GainNode', context, host.nodeOpen(context.handle, GAIN), 'gain', 1, 1);
  }

  // Makes a constant source's object out of one that has its prototype.
  function openConstant(object, context) {
    return keepNode(object, 'ConstantSourceNode', context, host.nodeOpen(context.handle, CONSTANT), 'constant', 0, 1);
  }

  // What the constructor of a node is given: the context's record and options that are an object or nothing.
  function constructorArguments(given, context, options, told) {
    var record;
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    record = call(weakMapGet, records, context);
    if (record === undefined || record.kind !== 'context')
      throw new TypeError(`${told}parameter 1 is not of type 'BaseAudioContext'.`);
    if (options !== undefined && options !== null && !isObject(options))
      throw new TypeError(`${told}parameter 2 is not of type 'Object'.`);
    return record;
  }

  // new GainNode(context, options).
  function newGain(object, given, context, options) {
    var told = "Failed to construct 'GainNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var gain = floatMember(options, 'gain', told);
    var node = openGain(object, record);
    applyOptions(node, settings, told);
    if (gain !== undefined) host.paramWrite(node.handle, 0, gain);
  }

  // new ConstantSourceNode(context, options).
  function newConstant(object, given, context, options) {
    var told = "Failed to construct 'ConstantSourceNode': ";
    var record = constructorArguments(given, context, options, told);
    var offset = floatMember(options, 'offset', told);
    var node = openConstant(object, record);
    if (offset !== undefined) host.paramWrite(node.handle, 0, offset);
  }

  // The members of OfflineAudioContextOptions, read in the order of their names.
  function contextOptions(value, told) {
    var made = { __proto__: null, channels: 1, length: 0, rate: 0 };
    var about = `${told}Failed to read the `;
    var member;
    if (value !== undefined && value !== null) member = value.length;
    if (member === undefined)
      throw new TypeError(`${about}'length' property from 'OfflineAudioContextOptions': Required member is undefined.`);
    made.length = member >>> 0;
    member = value.numberOfChannels;
    if (member !== undefined) made.channels = member >>> 0;
    member = value.sampleRate;
    if (member === undefined)
      throw new TypeError(`${about}'sampleRate' property from 'OfflineAudioContextOptions': Required member is undefined.`);
    made.rate = floatOf(member, `${about}'sampleRate' property from 'OfflineAudioContextOptions': `);
    return made;
  }

  // The arguments of new OfflineAudioContext: the options, or the channels, the length and the rate.
  function offlineArguments(given, first, second, third, told) {
    if (given === 1) {
      if (first !== undefined && first !== null && !isObject(first))
        throw new TypeError(`${told}The provided value is not of type 'OfflineAudioContextOptions'.`);
      return contextOptions(first, told);
    }
    if (given < 3) throw new TypeError(`${told}3 arguments required, but only ${given} present.`);
    return { __proto__: null, channels: first >>> 0, length: second >>> 0, rate: floatOf(third, told) };
  }

  // The context's record, over a new graph, and its destination.
  function openContext(object, asked) {
    var handle = host.contextOpen(asked.rate, asked.channels);
    var context = {
      __proto__: null,
      kind: 'context',
      handle: handle,
      object: object,
      destination: null,
      offline: true,
      rate: asked.rate,
      channels: asked.channels,
      length: asked.length,
      state: 'suspended'
    };
    var destination, node;
    keep(object, 'OfflineAudioContext', context);
    destination = create(host.prototype('AudioDestinationNode'));
    node = keepNode(destination, 'AudioDestinationNode', context, host.contextDestination(handle), 'destination', 1, 0);
    node.count = asked.channels;
    node.mode = 'explicit';
    context.destination = destination;
  }

  // new OfflineAudioContext(channels, length, rate) or (options).
  function newOffline(object, given, first, second, third) {
    var told = "Failed to construct 'OfflineAudioContext': ";
    var asked;
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    asked = offlineArguments(given, first, second, third, told);
    if (!host.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
    if (asked.channels < 1 || asked.channels > 32)
      throw host.domException('NotSupportedError', `${told}The number of channels provided (${asked.channels}) is outside the range [1, 32].`);
    if (asked.length < 1) throw host.domException('NotSupportedError', `${told}The number of frames provided (${asked.length}) is less than 1.`);
    if (asked.rate < 3000 || asked.rate > 768000)
      throw host.domException('NotSupportedError', `${told}The sample rate provided (${asked.rate}) is outside the range [3000, 768000].`);
    openContext(object, asked);
  }

  // The DOMException of the graph's answer to a connection, unless it was done.
  function refused(answer, told) {
    if (answer === 0) return;
    if (answer === 1)
      throw host.domException('IndexSizeError', `${told}The output or input index provided is outside the range of the node.`);
    if (answer === 2) throw host.domException('InvalidAccessError', `${told}The nodes belong to different contexts.`);
    throw host.domException('InvalidAccessError', `${told}The given destination is not connected.`);
  }

  // node.connect(destination, output, input) and node.connect(param, output).
  function connect(receiver, given, target, output, input) {
    var told = "Failed to execute 'connect' on 'AudioNode': ";
    var from = need(receiver, 'node');
    var to;
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    to = call(weakMapGet, records, target);
    if (to !== undefined && to.kind === 'node') {
      refused(host.connect(from.handle, output >>> 0, to.handle, input >>> 0), told);
      return target;
    }
    if (to !== undefined && to.kind === 'param') {
      refused(host.connectParam(from.handle, output >>> 0, to.node.handle, to.index), told);
      return undefined;
    }
    throw new TypeError(`${told}Overload resolution failed.`);
  }

  // node.disconnect in all its forms; an output or an input that is not named is every one.
  function disconnect(receiver, given, first, second, third) {
    var told = "Failed to execute 'disconnect' on 'AudioNode': ";
    var from = need(receiver, 'node');
    var to, kind, answer;
    if (given === 0) {
      host.disconnect(from.handle, -1, null, -1);
      return;
    }
    to = call(weakMapGet, records, first);
    kind = to === undefined ? undefined : to.kind;
    if (kind === 'node') {
      answer = host.disconnect(from.handle, given < 2 ? -1 : second >>> 0, to.handle, given < 3 ? -1 : third >>> 0);
      refused(answer, told);
      return;
    }
    if (kind === 'param' && given < 3) {
      answer = host.disconnectParam(from.handle, given < 2 ? -1 : second >>> 0, to.node.handle, to.index);
      refused(answer, told);
      return;
    }
    if (given >= 2) throw new TypeError(`${told}Overload resolution failed.`);
    // disconnect(output): an output with nothing to disconnect is no error.
    if (host.disconnect(from.handle, first >>> 0, null, -1) === 1) refused(1, told);
  }

  return {
    BaseAudioContext: {
      get_destination: function (receiver) { return need(receiver, 'context').destination; },
      get_sampleRate: function (receiver) { return need(receiver, 'context').rate; },
      get_currentTime: function (receiver) {
        var context = need(receiver, 'context');
        return host.contextFrame(context.handle) / context.rate;
      },
      get_state: function (receiver) { return need(receiver, 'context').state; },
      get_onstatechange: function (receiver) {
        need(receiver, 'context');
        return call(support.handlers.statechange.get, receiver);
      },
      set_onstatechange: function (receiver, value) {
        need(receiver, 'context');
        call(support.handlers.statechange.set, receiver, value);
      },
      createConstantSource: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('ConstantSourceNode'));
        openConstant(object, context);
        return object;
      },
      createGain: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('GainNode'));
        openGain(object, context);
        return object;
      },
      get_renderQuantumSize: function (receiver) {
        need(receiver, 'context');
        return 128;
      }
    },
    OfflineAudioContext: {
      construct: function (object, first, second, third) {
        newOffline(object, arguments.length - 1, first, second, third);
      },
      get_length: function (receiver) { return needOffline(receiver).length; }
    },
    AudioNode: {
      get_context: function (receiver) { return need(receiver, 'node').context.object; },
      get_numberOfInputs: function (receiver) { return need(receiver, 'node').inputs; },
      get_numberOfOutputs: function (receiver) { return need(receiver, 'node').outputs; },
      get_channelCount: function (receiver) { return need(receiver, 'node').count; },
      set_channelCount: function (receiver, value) {
        var node = need(receiver, 'node');
        setChannels(node, value >>> 0, node.mode, node.how, "Failed to set the 'channelCount' property on 'AudioNode': ");
      },
      get_channelCountMode: function (receiver) { return need(receiver, 'node').mode; },
      set_channelCountMode: function (receiver, value) {
        var node = need(receiver, 'node');
        var text = `${value}`;
        if (MODES[text] === undefined) return;
        setChannels(node, node.count, text, node.how, "Failed to set the 'channelCountMode' property on 'AudioNode': ");
      },
      get_channelInterpretation: function (receiver) { return need(receiver, 'node').how; },
      set_channelInterpretation: function (receiver, value) {
        var node = need(receiver, 'node');
        var text = `${value}`;
        if (INTERPRETATIONS[text] === undefined) return;
        setChannels(node, node.count, node.mode, text, "Failed to set the 'channelInterpretation' property on 'AudioNode': ");
      },
      connect: function (receiver, target, output, input) {
        return connect(receiver, arguments.length - 1, target, output, input);
      },
      disconnect: function (receiver, first, second, third) {
        disconnect(receiver, arguments.length - 1, first, second, third);
      }
    },
    AudioDestinationNode: {
      get_maxChannelCount: function (receiver) { return needDestination(receiver).context.channels; }
    },
    GainNode: {
      construct: function (object, context, options) { newGain(object, arguments.length - 1, context, options); }
    },
    ConstantSourceNode: {
      construct: function (object, context, options) { newConstant(object, arguments.length - 1, context, options); }
    }
  };
})
