// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // Web Audio: BaseAudioContext, OfflineAudioContext, AudioContext, AudioNode and its nodes, AudioParam, AudioListener,
  // AudioBuffer and PeriodicWave over the engine's graph, which the natives of bind/web-audio.c reach.  What a page
  // sees is this group's object; its values are in a record in a WeakMap, which the page never sees, and the record
  // holds the handle
  // of the engine's context, node, buffer or wave.  A node's record holds its context's record and its parameters'
  // objects, whose records hold the node's back, and a context's holds its destination and the sources that were
  // started: a node the page lets go goes with its wrapper, as far as nothing in the graph keeps it, but a started
  // source stays with its context until it has ended.  A buffer's record holds the Float32Array of each channel a
  // page asked for, so that every call gives the same one.  The records are in one WeakMap for all the frames of a
  // page, so a node of one frame's context connects in a call another's interface makes.  The source names no global
  // and calls no method of a built-in prototype: the handlers and the events come in with host.support().
  // An offline context computes on a thread of the engine's: from startRendering until its end was told, the group
  // that started it holds its record in busy under the context's number, and the engine's news (__news) become tasks
  // that end its sources, stop it, settle the promises and fire the events.
  // decodeAudioData takes the ArrayBuffer's bytes and has them decoded on a parse thread (webaudio/decode.h); the
  // engine's news (__decoded) becomes a task that makes the AudioBuffer and settles the promise and the callbacks.
  // The nodes that shape sound (delay, channel splitter and merger, stereo panner, biquad filter, wave shaper,
  // analyser, convolver, dynamics compressor and panner) are made with host.nodeMake, an IIR filter with host.iirMake,
  // which takes its coefficients as doubles.  A node whose channel settings are held has them in its record's limits; a
  // node's options are checked before its node is made.
  // A media element's sound goes into an AudioContext's graph with host.mediaMake, once for each element; the record of
  // its node is kept while the element lasts, so that a node the page let go goes on playing it.
  // A script processor runs while it has a connection, and its context keeps it then, so that one the page let go goes
  // on; the engine's news of its blocks become tasks that hand each block to its script (audioprocess) and answer it.
  // A context's listener is the graph's, made a page's object when it is first read; its record is like a node's where
  // its parameters need it.  A panner's settings are kept in its record and given to the engine all at once
  // (host.pannerSet).
  // An AudioContext plays in real time (webaudio/live.h).  It is 'suspended' until it may run: not closed, asked to
  // play (suspend() and resume() say so) and touched by the user, which only the constructor, resume() and a
  // source's start() look at.  Its state, the promises of the call and statechange come together in one task, the event
  // after the promises' reactions.  While it runs and has a source that sounds, the busy of its own group holds it, so
  // that a page that forgot it still hears it; otherwise it goes with its wrapper.
  // A context's audioWorklet is made when it is first read, with the page's end of a port whose other end goes to the
  // worklet's scope.  The scope is made by the first addModule (host.workletOpen) and talked to over a hidden pair
  // (support.workletLink); the sink of that pair holds only the addModule promises that wait, never the context, so
  // that a context with nothing waiting goes with its wrapper and its scope with it.
  // The scope tells the processor names it registered ([10, name, descriptors]) before addModule's answer, and a
  // processor's failure ([[12, tag], message, filename, line, column]); the worklet's record keeps the names, and a weak
  // set of its nodes, which the failures are found in.  new AudioWorkletNode asks the scope for its processor over the
  // same hidden pair ([3, tag], then [2, tag, name, options] with the processor's end of the node's port), and its
  // parameters are read through an AudioParamMap over the node's record.
  var call = host.call;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var RangeError = host.RangeError;
  var defineProperty = host.defineProperty;
  var symbolIterator = host.symbolIterator;
  var records = host.registry(new host.WeakMap());
  var support = host.support();

  // The offline contexts this group computes, by the engine's number of each.
  var busy = create(null);

  // The record of the node that plays each media element's sound.
  var taps = new host.WeakMap();

  // host.mediaMake's answers for an element it cannot take.
  var MEDIA_TAKEN = 1;
  var MEDIA_OTHER = 2;

  // What each decodeAudioData of this group waits for, by the engine's number of the decoding.
  var decodings = create(null);

  // The most AudioContexts a page has open at once, and the latency hints there are (AudioContextLatencyCategory).
  var MOST_PLAYING = 32;
  var LATENCIES = { __proto__: null, 'balanced': 0, 'interactive': 1, 'playback': 2 };

  // What the engine tells of a computing context, one bit each.
  var NEWS_ENDED = 1;
  var NEWS_SUSPENDED = 2;
  var NEWS_COMPLETE = 4;

  // The kinds of nodes host.nodeOpen makes.
  var GAIN = 0;
  var CONSTANT = 1;
  var BUFFER_SOURCE = 2;
  var OSCILLATOR = 3;

  // The kinds of nodes host.nodeMake makes.
  var DELAY = 4;
  var SPLITTER = 5;
  var MERGER = 6;
  var STEREO_PANNER = 7;
  var BIQUAD = 8;
  var SHAPER = 9;
  var ANALYSER = 10;
  var CONVOLVER = 11;
  var COMPRESSOR = 12;
  var PANNER = 14;

  // The number of a panner's parameters, its position and the direction it faces.
  var PANNER_PARAMS = 6;

  // The number of the listener's parameters: its position, the direction it looks and the direction up.
  var LISTENER_PARAMS = 9;

  // The values of BiquadFilterType, with the numbers the graph has for them, and of OverSampleType, with how many
  // times the rate each is.
  var FILTERS = {
    __proto__: null, 'lowpass': 0, 'highpass': 1, 'bandpass': 2, 'lowshelf': 3, 'highshelf': 4, 'peaking': 5, 'notch': 6,
    'allpass': 7
  };
  var OVERSAMPLES = { __proto__: null, 'none': 1, '2x': 2, '4x': 4 };

  // The values of DistanceModelType, with the numbers the graph has for them, and of PanningModelType.  A panner of
  // 'HRTF' sounds as one of 'equalpower' here.
  var DISTANCES = { __proto__: null, 'linear': 0, 'inverse': 1, 'exponential': 2 };
  var PANNINGS = { __proto__: null, 'equalpower': true, 'HRTF': true };

  // The channel settings a kind of node holds to: a fixed count, mode or interpretation, another of which is an
  // InvalidStateError, or a most of the count and a mode it never has, which are a NotSupportedError.
  var MERGER_LIMITS = { __proto__: null, count: 1, mode: 'explicit' };
  var PANNER_LIMITS = { __proto__: null, most: 2, never: 'max' };

  // The waveforms of OscillatorType, with the numbers host.waveShape has for the four shapes, and every value of the
  // enumeration.
  var SHAPES = { __proto__: null, 'sine': 0, 'square': 1, 'sawtooth': 2, 'triangle': 3 };
  var TYPES = { __proto__: null, 'sine': 0, 'square': 1, 'sawtooth': 2, 'triangle': 3, 'custom': 4 };

  // The most cents either way a detune of an oscillator is of.
  var DETUNE_MOST = 153600;

  // The changes of a parameter's schedule, as host.paramEvent numbers them.
  var SET = 0;
  var LINEAR = 1;
  var EXPONENTIAL = 2;
  var TARGET = 3;
  var CANCEL = 4;
  var HOLD = 5;

  // The values of ChannelCountMode and ChannelInterpretation, with the numbers the graph has for them.
  var MODES = { __proto__: null, 'max': 0, 'clamped-max': 1, 'explicit': 2 };
  var INTERPRETATIONS = { __proto__: null, 'speakers': 0, 'discrete': 1 };

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  // Adds to one of this group's own lists, whatever a page put on Array.prototype.
  function append(list, value) {
    defineProperty(list, list.length, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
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

  // The record of a receiver that is an AudioContext.
  function needOnline(receiver) {
    var context = need(receiver, 'context');
    if (context.offline) throw new TypeError('Illegal invocation');
    return context;
  }

  // The record of a receiver that is a context's destination.
  function needDestination(receiver) {
    return needType(receiver, 'destination');
  }

  // The record of a receiver that is a node of one kind.
  function needType(receiver, type) {
    var node = need(receiver, 'node');
    if (node.type !== type) throw new TypeError('Illegal invocation');
    return node;
  }

  // The record of a receiver that is one of the three sources.
  function needSource(receiver) {
    var node = need(receiver, 'node');
    if (node.type !== 'constant' && node.type !== 'buffer' && node.type !== 'oscillator') throw new TypeError('Illegal invocation');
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
      how: 'speakers',
      limits: null,
      params: []
    };
    keep(object, name, node);
    return node;
  }

  // Gives a node the object of its next parameter, which is the graph's parameter at that place, and its record.  A
  // least and a most here take the place of the graph's, for a range that depends on the context.
  function addParam(node) {
    var object = create(host.prototype('AudioParam'));
    var index = node.params.length;
    var param = {
      __proto__: null,
      kind: 'param',
      node: node,
      index: index,
      object: object,
      fixedRate: false,
      rate: host.paramInfo(node.handle, index, 3) ? 'a-rate' : 'k-rate',
      least: undefined,
      most: undefined
    };
    call(weakMapSet, records, object, param);
    host.brand(object, 'AudioParam');
    append(node.params, param);
    return param;
  }

  // Throws unless a node of limits may have these channel settings.
  function checkChannels(limits, count, mode, how, told) {
    if (limits === null) return;
    if (limits.fixed !== undefined && (count !== limits.fixed || mode !== 'explicit'))
      throw host.domException('NotSupportedError',
        `${told}The channel count and its mode of this node cannot be changed from ${limits.fixed} and 'explicit'.`);
    if (limits.count !== undefined && count !== limits.count)
      throw host.domException('InvalidStateError', `${told}The channel count of this node cannot be changed from ${limits.count}.`);
    if (limits.mode !== undefined && mode !== limits.mode)
      throw host.domException('InvalidStateError', `${told}The channel count mode of this node cannot be changed from '${limits.mode}'.`);
    if (limits.how !== undefined && how !== limits.how)
      throw host.domException('InvalidStateError', `${told}The channel interpretation of this node cannot be changed from '${limits.how}'.`);
    if (limits.most !== undefined && count > limits.most)
      throw host.domException('NotSupportedError', `${told}The channel count provided (${count}) is greater than the maximum (${limits.most}).`);
    if (limits.never !== undefined && mode === limits.never)
      throw host.domException('NotSupportedError', `${told}The channel count mode '${mode}' is not supported by this node.`);
  }

  // Throws, before its node is made, unless the channel settings the options name are ones it may have; count, mode and
  // how are the node's where the options name none.
  function checkNodeOptions(limits, count, mode, how, options, told) {
    if (options.count !== undefined) count = options.count;
    if (options.mode !== undefined) mode = options.mode;
    if (options.how !== undefined) how = options.how;
    checkChannels(limits, count, mode, how, told);
    if (count < 1 || count > 32)
      throw host.domException('NotSupportedError', `${told}The channel count provided (${count}) is outside the range [1, 32].`);
  }

  // Gives a node its channelCount, channelCountMode and channelInterpretation, as a setter or its options ask.
  function setChannels(node, count, mode, how, told) {
    checkChannels(node.limits, count, mode, how, told);
    if (node.type === 'destination' && node.context.offline && count !== node.count)
      throw host.domException('InvalidStateError', `${told}The channel count of an offline destination cannot be changed.`);
    if (node.type === 'destination' && !node.context.offline && count > node.context.channels)
      throw host.domException('IndexSizeError', `${told}The channel count provided (${count}) is greater than the maximum (${node.context.channels}).`);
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
    var node = keepNode(object, 'GainNode', context, host.nodeOpen(context.handle, GAIN), 'gain', 1, 1);
    addParam(node);
    return node;
  }

  // Makes a constant source's object out of one that has its prototype.
  function openConstant(object, context) {
    var node = keepNode(object, 'ConstantSourceNode', context, host.nodeOpen(context.handle, CONSTANT), 'constant', 0, 1);
    addParam(node);
    return node;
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

  // The members of OfflineAudioContextOptions and of AudioBufferOptions, read in the order of their names.
  function sizeOptions(value, dictionary, told) {
    var made = { __proto__: null, channels: 1, length: 0, rate: 0 };
    var about = `${told}Failed to read the `;
    var member;
    if (value !== undefined && value !== null) member = value.length;
    if (member === undefined)
      throw new TypeError(`${about}'length' property from '${dictionary}': Required member is undefined.`);
    made.length = member >>> 0;
    member = value.numberOfChannels;
    if (member !== undefined) made.channels = member >>> 0;
    member = value.sampleRate;
    if (member === undefined)
      throw new TypeError(`${about}'sampleRate' property from '${dictionary}': Required member is undefined.`);
    made.rate = floatOf(member, `${about}'sampleRate' property from '${dictionary}': `);
    return made;
  }

  // The channels, the frames and the rate a context or a buffer may have.
  function checkSizes(asked, told) {
    if (asked.channels < 1 || asked.channels > 32)
      throw host.domException('NotSupportedError', `${told}The number of channels provided (${asked.channels}) is outside the range [1, 32].`);
    if (asked.length < 1) throw host.domException('NotSupportedError', `${told}The number of frames provided (${asked.length}) is less than 1.`);
    if (asked.rate < 3000 || asked.rate > 768000)
      throw host.domException('NotSupportedError', `${told}The sample rate provided (${asked.rate}) is outside the range [3000, 768000].`);
  }

  // The arguments of new OfflineAudioContext: the options, or the channels, the length and the rate.
  function offlineArguments(given, first, second, third, told) {
    if (given === 1) {
      if (first !== undefined && first !== null && !isObject(first))
        throw new TypeError(`${told}The provided value is not of type 'OfflineAudioContextOptions'.`);
      return sizeOptions(first, 'OfflineAudioContextOptions', told);
    }
    if (given < 3) throw new TypeError(`${told}3 arguments required, but only ${given} present.`);
    return { __proto__: null, channels: first >>> 0, length: second >>> 0, rate: floatOf(third, told) };
  }

  // The context's record, over a new graph, and its destination.  An offline one computes its length; another plays.
  function openContext(object, asked, offline) {
    var handle = host.contextOpen(asked.rate, asked.channels, offline ? 0 : 1);
    var context = {
      __proto__: null,
      kind: 'context',
      handle: handle,
      object: object,
      destination: null,
      listener: null,
      offline: offline,
      rate: asked.rate,
      channels: asked.channels,
      length: asked.length,
      state: 'suspended',
      number: host.contextNumber(handle),
      started: false,
      resolve: null,
      rendered: null,
      stops: create(null),
      sounding: create(null),
      // What the news told that waits for the script processors' blocks, and whether a task will go on with it.
      kept: 0,
      posted: false,
      shapes: create(null),
      // Of an AudioContext: whether the page wants it to play, was closed (asked) or cannot play; whether its live
      // was asked to run; the resume() promises that wait; and currentTime as the turn it was read in had it.
      wanted: true,
      closing: false,
      failed: false,
      running: false,
      stirring: false,
      waiting: [],
      turn: undefined,
      time: 0,
      // Its audioWorklet and what stands for its scope, made when it is first read.
      worklet: null,
      // The frame that made it, and the group's own table and helpers, which its events and tasks use.
      attached: host.attached,
      activated: host.activated,
      busy: busy,
      support: support
    };
    var destination, node;
    keep(object, offline ? 'OfflineAudioContext' : 'AudioContext', context);
    destination = create(host.prototype('AudioDestinationNode'));
    node = keepNode(destination, 'AudioDestinationNode', context, host.contextDestination(handle), 'destination', 1, 1);
    node.count = asked.channels;
    node.mode = 'explicit';
    context.destination = destination;
    return context;
  }

  // The listener's object of a context, made when it is first read: its record holds its handle and parameters.
  function listenerOf(context) {
    var object, listener, index;
    if (context.listener !== null) return context.listener;
    object = create(host.prototype('AudioListener'));
    listener = {
      __proto__: null,
      kind: 'listener',
      handle: host.contextListener(context.handle),
      object: object,
      context: context,
      params: []
    };
    call(weakMapSet, records, object, listener);
    host.brand(object, 'AudioListener');
    for (index = 0; index < LISTENER_PARAMS; index++) addParam(listener);
    context.listener = object;
    return object;
  }

  // new OfflineAudioContext(channels, length, rate) or (options).
  function newOffline(object, given, first, second, third) {
    var told = "Failed to construct 'OfflineAudioContext': ";
    var asked;
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    asked = offlineArguments(given, first, second, third, told);
    if (!host.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
    checkSizes(asked, told);
    openContext(object, asked, true);
  }

  // A latencyHint of AudioContextOptions, which is checked and not used: a finite number or a category.
  function checkLatency(value, told) {
    if (typeof value === 'number') {
      if (value - value !== 0) throw new TypeError(`${told}The provided double value is non-finite.`);
      return;
    }
    enumOf(value, LATENCIES, 'AudioContextLatencyCategory', told);
  }

  // new AudioContext(options), whose members are read in the order of their names.
  function newAudio(object, options) {
    var told = "Failed to construct 'AudioContext': ";
    var rate = 48000;
    var member, context;
    if (options !== undefined && options !== null) {
      if (!isObject(options)) throw new TypeError(`${told}The provided value is not of type 'AudioContextOptions'.`);
      member = options.latencyHint;
      if (member !== undefined) checkLatency(member, told);
      member = options.sampleRate;
      if (member !== undefined) rate = floatOf(member, `${told}Failed to read the 'sampleRate' property from 'AudioContextOptions': `);
    }
    if (!host.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
    if (rate < 3000 || rate > 768000)
      throw host.domException('NotSupportedError', `${told}The sample rate provided (${rate}) is outside the range [3000, 768000].`);
    if (host.contextCount(MOST_PLAYING) >= MOST_PLAYING)
      throw host.domException('NotSupportedError', `${told}The number of hardware contexts provided is not less than the maximum (${MOST_PLAYING}).`);
    context = openContext(object, { __proto__: null, channels: 2, length: 0, rate: rate }, false);
    consider(context);
  }

  // ---- The playing of an AudioContext.

  // Whether a source that was started has not ended.
  function hasSounding(context) {
    var tag;
    for (tag in context.sounding) return true;
    return false;
  }

  // Keeps a playing context that has a source that sounds in its group's busy, and lets one with none go with its
  // wrapper.
  function hold(context) {
    if (context.offline) return;
    if (context.state === 'running' && !context.closing && hasSounding(context)) context.busy[context.number] = context;
    else delete context.busy[context.number];
  }

  // Rejects the resume() promises of a list.
  function rejectResumes(list, told) {
    var index;
    for (index = 0; index < list.length; index++)
      list[index].reject(host.domException('InvalidStateError', told));
  }

  // The task of a context that was run: running, the resume() promises it was run for, and statechange.
  function started(context, waiting) {
    var changed = context.state !== 'running' && context.state !== 'closed';
    var index;
    context.turn = undefined;
    endSources(context);
    if (changed) context.state = 'running';
    hold(context);
    for (index = 0; index < waiting.length; index++) waiting[index].resolve();
    if (changed) tellLater(context);
  }

  // Runs a context that may: not closed, wanted and touched by the user.  A live that cannot be made leaves it
  // suspended, and the resume() promises rejected.
  function consider(context) {
    var waiting;
    if (context.closing || context.failed || !context.wanted || !context.attached() || !context.activated()) return;
    if (context.running && context.waiting.length === 0) return;
    if (!context.running) {
      if (host.liveOpen(context.handle) !== 0) {
        context.failed = true;
        waiting = context.waiting;
        context.waiting = [];
        rejectResumes(waiting, "Failed to execute 'resume' on 'AudioContext': The audio cannot be started.");
        return;
      }
      context.running = true;
      if (context.worklet !== null && context.worklet.seat !== null) host.workletLive(context.worklet.seat, context.handle);
    }
    waiting = context.waiting;
    context.waiting = [];
    context.support.post(function () { started(context, waiting); });
    computeLater(context);
  }

  // Has the thread compute what was scheduled, once this task is over.  A context that begins to sound is computed
  // far ahead at once; done earlier, what the task goes on to schedule from its currentTime would be in the past.
  function computeLater(context) {
    if (context.stirring) return;
    context.stirring = true;
    context.support.post(function () {
      context.stirring = false;
      if (context.running && !context.closing) host.liveRun(context.handle, 1);
    });
  }

  // Calls back after the reactions of the promises just resolved.
  function afterReactions(context, callback) {
    context.support.then(new context.support.Promise(function (done) { done(); }), callback);
  }

  // statechange, after the reactions of the promises just resolved.
  function tellLater(context) {
    afterReactions(context, function () { tell(context, 'statechange'); });
  }

  // context.resume() of an AudioContext: the promise waits until it runs.
  function resumeAudio(receiver) {
    return new support.Promise(function (resolve, reject) {
      var told = "Failed to execute 'resume' on 'AudioContext': ";
      var context = needOnline(receiver);
      if (!context.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
      if (context.closing) throw host.domException('InvalidStateError', `${told}Cannot resume a closed AudioContext.`);
      if (context.failed) throw host.domException('InvalidStateError', `${told}The audio cannot be started.`);
      context.wanted = true;
      append(context.waiting, { __proto__: null, resolve: resolve, reject: reject });
      consider(context);
    });
  }

  // The task of suspend().
  function suspended(context, resolve) {
    var changed = context.state === 'running';
    context.turn = undefined;
    endSources(context);
    if (changed) context.state = 'suspended';
    hold(context);
    resolve();
    if (changed) tellLater(context);
  }

  // context.suspend() of an AudioContext.
  function suspendAudio(receiver) {
    return new support.Promise(function (resolve) {
      var told = "Failed to execute 'suspend' on 'AudioContext': ";
      var context = needOnline(receiver);
      if (!context.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
      if (context.closing) throw host.domException('InvalidStateError', `${told}Cannot suspend a closed AudioContext.`);
      context.wanted = false;
      if (context.running) {
        host.liveRun(context.handle, 0);
        context.running = false;
      }
      context.support.post(function () { suspended(context, resolve); });
    });
  }

  // The task of close(): closed, the promise, the resume() promises that waited, and statechange.
  function closed(context, resolve, waiting) {
    var changed = context.state !== 'closed';
    context.turn = undefined;
    endSources(context);
    context.state = 'closed';
    hold(context);
    resolve();
    rejectResumes(waiting, "Failed to execute 'resume' on 'AudioContext': The context was closed.");
    if (changed) tellLater(context);
  }

  // context.close() of an AudioContext: its playing ends now, and the state in a task.
  function closeAudio(receiver) {
    return new support.Promise(function (resolve) {
      var told = "Failed to execute 'close' on 'AudioContext': ";
      var context = needOnline(receiver);
      var waiting;
      if (!context.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
      if (context.closing) throw host.domException('InvalidStateError', `${told}Cannot close a closed AudioContext.`);
      context.closing = true;
      context.running = false;
      endWorklet(context);
      waiting = context.waiting;
      context.waiting = [];
      host.liveClose(context.handle);
      context.support.post(function () { closed(context, resolve, waiting); });
    });
  }

  // ---- A context's audio worklet.

  // The values of the credentials of addModule.
  var CREDENTIALS = { __proto__: null, 'omit': true, 'same-origin': true, 'include': true };

  // The times a worklet that cannot be made now is tried again, 50 ms apart.
  var WORKLET_TRIES = 20;

  // The note of a scope's link for a scope that failed (BIND_NOTE_FAILED).
  var WORKLET_SCOPE_FAILED = 2;

  // The contexts with a scope, which a scope's sink finds by their numbers (weak, made with the first scope).
  var workletContexts = null;

  // context.audioWorklet: made when first read, the same object after.
  function worklet(receiver) {
    var context = need(receiver, 'context');
    var object, ports;
    if (context.worklet !== null) return context.worklet.object;
    ports = support.channel();
    object = create(host.prototype('AudioWorklet'));
    keep(object, 'AudioWorklet', { __proto__: null, kind: 'worklet', context: context });
    context.worklet = {
      __proto__: null,
      object: object,
      // The page's end of the shared port, and the end that waits to go to the scope.
      port: ports[0],
      far: ports[1],
      // Of the scope: its handle, the link to it, whether it is being made or has ended, and the addModule calls that
      // wait, by number.
      seat: null,
      link: null,
      opening: false,
      ended: false,
      adds: create(null),
      serial: 0,
      // The processors its scope registered, by name, and the nodes made of them (weak, made with the first).
      names: create(null),
      nodes: null
    };
    return object;
  }

  // Rejects the addModule calls that wait.
  function failAdds(adds) {
    var id, add;
    for (id in adds) {
      add = adds[id];
      delete adds[id];
      add.reject(host.domException('AbortError', "Failed to execute 'addModule' on 'Worklet': The module could not be loaded."));
    }
  }

  // The context of a number that has a scope, or null once it is gone.
  function workletContext(number) {
    var list = support.live(workletContexts);
    var index;
    for (index = 0; index < list.length; index++)
      if (list[index].number === number) return list[index];
    return null;
  }

  // What a scope's link hands to: it holds the waiting calls, the processor names and the context's number, never the
  // context.
  function workletSink(adds, names, number) {
    return {
      __proto__: null,
      message: function (data) {
        var add;
        if (data === null || typeof data !== 'object') return;
        if (data[0] === 10) {
          names[data[1]] = data[2];
          return;
        }
        if (data[0] !== null && typeof data[0] === 'object') {
          if (data[0][0] === 12) failedNode(number, data[0][1], data[1], data[2], data[3], data[4]);
          return;
        }
        if (data[0] !== 11) return;
        add = adds[data[1]];
        if (add === undefined) return;
        delete adds[data[1]];
        if (data[2] === 0) add.resolve();
        else if (data[2] === 1)
          add.reject(host.domException('AbortError', "Failed to execute 'addModule' on 'Worklet': The module could not be loaded."));
        else add.reject(data[3]);
      },
      failed: function () {},
      // The scope ended or could not run: what waits is let go, and the next addModule makes another.  A scope that
      // failed is told to each of its nodes, and no node waits for its processor any more.
      note: function (what) {
        var context = workletContext(number);
        var nodes, index;
        if (context !== null) {
          context.worklet.ended = true;
          nodes = workletNodes(context);
          for (index = 0; index < nodes.length; index++) {
            if (what === WORKLET_SCOPE_FAILED) processorFailed(nodes[index], "The audio worklet's scope failed.", '', 0, 0);
            host.workletGone(context.handle, nodes[index].tag);
          }
        }
        failAdds(adds);
      }
    };
  }

  // The records of a context's worklet nodes that are still there.
  function workletNodes(context) {
    var made = [];
    var list, index;
    if (context.worklet.nodes === null) return made;
    list = support.live(context.worklet.nodes);
    for (index = 0; index < list.length; index++) append(made, call(weakMapGet, records, list[index]));
    return made;
  }

  // The scope told that the processor of a node of a number failed.
  function failedNode(number, tag, message, filename, lineno, colno) {
    var context = workletContext(number);
    var nodes, index;
    if (context === null) return;
    nodes = workletNodes(context);
    for (index = 0; index < nodes.length; index++)
      if (nodes[index].tag === tag) processorFailed(nodes[index], message, filename, lineno, colno);
  }

  // A node's processorerror, told once, with a line on the console.
  function processorFailed(node, message, filename, lineno, colno) {
    var text = message;
    if (node.processorFailed) return;
    node.processorFailed = true;
    if (filename !== '') text = `${message} (at ${filename}:${lineno}:${colno})`;
    support.report(text);
    support.fireAt(node.object, support.errorEvent(message, filename, lineno, colno), 'processorerror');
  }

  // Asks a scope that is there for one addModule.
  function askAdd(context, id) {
    var add = context.worklet.adds[id];
    context.worklet.link.post([1, id, add.url, add.credentials, add.record]);
  }

  // Makes the context's scope, trying again a while when none can be made now, and asks it for the calls that wait.
  function openWorklet(context, tries) {
    var scope = context.worklet;
    var opened, id, ports;
    if (context.closing || !context.attached()) {
      scope.opening = false;
      failAdds(scope.adds);
      return;
    }
    opened = host.workletOpen(context.handle, context.offline);
    if (opened === null) {
      if (tries < WORKLET_TRIES) {
        support.later(function () { openWorklet(context, tries + 1); }, 50);
        return;
      }
      scope.opening = false;
      failAdds(scope.adds);
      return;
    }
    // A scope made again is given a port of its own, which is the worklet's from now on.
    if (scope.far === null) {
      ports = support.channel();
      scope.port = ports[0];
      scope.far = ports[1];
    }
    if (workletContexts === null) workletContexts = support.weakSet();
    workletContexts.add(context);
    scope.opening = false;
    scope.ended = false;
    scope.seat = opened[0];
    scope.names = create(null);
    scope.link = support.workletLink(opened[1], workletSink(scope.adds, scope.names, context.number));
    scope.link.post([5], [scope.far]);
    scope.far = null;
    if (context.running) host.workletLive(scope.seat, context.handle);
    for (id in scope.adds) askAdd(context, +id);
  }

  // Ends the context's scope, when it has one, and lets go of the calls that wait.
  function endWorklet(context) {
    var scope = context.worklet;
    if (scope === null) return;
    if (scope.seat !== null) {
      host.workletEnd(scope.seat);
      scope.link.shut();
      scope.seat = null;
      scope.link = null;
    }
    scope.ended = true;
    failAdds(scope.adds);
  }

  // The credentials of addModule's options.
  function credentialsOf(options, told) {
    var value, text;
    if (options === undefined || options === null) return 'same-origin';
    if (!isObject(options)) throw new TypeError(`${told}The provided value is not of type 'WorkletOptions'.`);
    value = options.credentials;
    if (value === undefined) return 'same-origin';
    text = `${value}`;
    if (CREDENTIALS[text] === undefined)
      throw new TypeError(`${told}Failed to read the 'credentials' property from 'WorkletOptions': The provided value '${text}' is not a valid enum value of type RequestCredentials.`);
    return text;
  }

  // worklet.addModule(moduleURL, options): the promise resolves once the module ran in the scope.
  function addModule(receiver, given, moduleURL, options) {
    return new support.Promise(function (resolve, reject) {
      var told = "Failed to execute 'addModule' on 'Worklet': ";
      var record = need(receiver, 'worklet');
      var context = record.context;
      var scope = context.worklet;
      var url, credentials, id, blob;
      if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
      url = `${moduleURL}`;
      credentials = credentialsOf(options, told);
      if (!context.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
      url = support.url(url);
      if (context.closing) throw host.domException('AbortError', `${told}The AudioContext was closed.`);
      // The scope may name the object URLs made here.
      support.share();
      // The Blob an object URL names is taken now: the page may revoke the URL right after this call.
      blob = support.blob(url);
      scope.serial += 1;
      id = scope.serial;
      scope.adds[id] = { __proto__: null, resolve: resolve, reject: reject, url: url, credentials: credentials,
        record: blob, context: context };
      if (scope.seat !== null && !scope.ended) {
        askAdd(context, id);
        return;
      }
      if (scope.opening) return;
      // One that ended is let go before another is made.
      if (scope.seat !== null) {
        host.workletEnd(scope.seat);
        scope.link.shut();
        scope.seat = null;
        scope.link = null;
      }
      scope.opening = true;
      openWorklet(context, 0);
    });
  }

  // ---- The nodes of a context's audio worklet.

  // A member of AudioWorkletNodeOptions that is a sequence of unsigned long, or undefined when not given.
  function countsMember(value, name, told) {
    var member = memberOf(value, name);
    if (member === undefined) return undefined;
    return numberList(member, function (item) { return item >>> 0; }, told);
  }

  // A member that is a count of inputs or outputs: an unsigned long, 1 when not given.
  function portsMember(value, name) {
    var member = memberOf(value, name);
    if (member === undefined) return 1;
    return member >>> 0;
  }

  // parameterData, a record of parameter names to numbers: a list of [name, number] pairs, or undefined.
  function parameterData(value, told) {
    var member = memberOf(value, 'parameterData');
    var pairs = [];
    var keys, index, descriptor, key, pair;
    if (member === undefined) return undefined;
    if (!isObject(member)) throw new TypeError(`${told}Failed to read the 'parameterData' property: The provided value is not of type 'record<DOMString, double>'.`);
    keys = host.reflectOwnKeys(member);
    for (index = 0; index < keys.length; index++) {
      key = keys[index];
      descriptor = host.getOwnPropertyDescriptor(member, key);
      if (descriptor === undefined || !descriptor.enumerable) continue;
      pair = [];
      append(pair, `${key}`);
      append(pair, floatOf(member[key], `${told}Failed to read the 'parameterData' property: `));
      append(pairs, pair);
    }
    return pairs;
  }

  // The members of AudioWorkletNodeOptions, read in the order of the dictionary: AudioNodeOptions' first.
  function workletOptions(value, told) {
    var made = { __proto__: null, settings: nodeOptions(value, told) };
    var processorOptions;
    made.inputs = portsMember(value, 'numberOfInputs');
    made.outputs = portsMember(value, 'numberOfOutputs');
    made.counts = countsMember(value, 'outputChannelCount', told);
    made.data = parameterData(value, told);
    processorOptions = memberOf(value, 'processorOptions');
    if (processorOptions !== undefined && processorOptions !== null && !isObject(processorOptions))
      throw new TypeError(`${told}Failed to read the 'processorOptions' property: The provided value is not of type 'object'.`);
    made.processorOptions = processorOptions;
    return made;
  }

  // Throws unless a node may have these inputs, outputs and channels of each output.
  function checkWorkletPorts(options, told) {
    var index, counts;
    if (options.inputs === 0 && options.outputs === 0)
      throw host.domException('NotSupportedError', `${told}The node cannot have no inputs and no outputs.`);
    if (options.inputs > 32)
      throw host.domException('NotSupportedError', `${told}The number of inputs provided (${options.inputs}) is greater than the maximum (32).`);
    if (options.outputs > 32)
      throw host.domException('NotSupportedError', `${told}The number of outputs provided (${options.outputs}) is greater than the maximum (32).`);
    counts = options.counts;
    if (counts === undefined) return;
    if (counts.length !== options.outputs)
      throw host.domException('IndexSizeError', `${told}The length of outputChannelCount (${counts.length}) does not match the number of outputs (${options.outputs}).`);
    for (index = 0; index < counts.length; index++)
      if (counts[index] < 1 || counts[index] > 32)
        throw host.domException('NotSupportedError', `${told}The channel count provided (${counts[index]}) is outside the range [1, 32].`);
  }

  // The options a processor is given: a dictionary with the members the page gave, numberOfInputs and numberOfOutputs
  // always.
  function sentOptions(options) {
    var made = create(null);
    var data, index;
    function put(name, value) {
      defineProperty(made, name, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
    }
    if (options.settings.count !== undefined) put('channelCount', options.settings.count);
    if (options.settings.mode !== undefined) put('channelCountMode', options.settings.mode);
    if (options.settings.how !== undefined) put('channelInterpretation', options.settings.how);
    put('numberOfInputs', options.inputs);
    put('numberOfOutputs', options.outputs);
    if (options.counts !== undefined) put('outputChannelCount', options.counts);
    if (options.data !== undefined) {
      data = create(null);
      for (index = 0; index < options.data.length; index++)
        defineProperty(data, options.data[index][0],
          { __proto__: null, value: options.data[index][1], writable: true, enumerable: true, configurable: true });
      put('parameterData', data);
    }
    if (options.processorOptions !== undefined) put('processorOptions', options.processorOptions);
    return made;
  }

  // The parameters of a node from the descriptors of its processor, and the values parameterData gives them.
  function addWorkletParams(node, descriptors, data) {
    var index, at;
    node.names = [];
    for (index = 0; index < descriptors.length; index++) {
      addParam(node);
      append(node.names, descriptors[index][0]);
    }
    if (data === undefined) return;
    for (index = 0; index < data.length; index++)
      for (at = 0; at < node.names.length; at++)
        if (node.names[at] === data[index][0]) host.paramWrite(node.handle, at, data[index][1]);
  }

  // Asks a context's scope for the processor of a node, over the node's own pair of ports.  A clone that fails throws,
  // and no processor comes.
  function askProcessor(context, node, name, options) {
    var link = context.worklet.link;
    var ports = support.channel();
    node.port = ports[0];
    link.post([3, node.tag]);
    try {
      link.post([2, node.tag, name, sentOptions(options)], [ports[1]]);
    } catch (e) {
      host.workletGone(context.handle, node.tag);
      support.closePort(ports[0]);
      support.closePort(ports[1]);
      throw e;
    }
  }

  // new AudioWorkletNode(context, name, options).
  function newWorklet(object, given, context, name, options) {
    var told = "Failed to construct 'AudioWorkletNode': ";
    var record, asked, scope, descriptors, flat, index, handle, node;
    if (given < 2) throw new TypeError(`${told}2 arguments required, but only ${given} present.`);
    record = call(weakMapGet, records, context);
    if (record === undefined || record.kind !== 'context')
      throw new TypeError(`${told}parameter 1 is not of type 'BaseAudioContext'.`);
    name = `${name}`;
    if (options !== undefined && options !== null && !isObject(options))
      throw new TypeError(`${told}parameter 3 is not of type 'AudioWorkletNodeOptions'.`);
    asked = workletOptions(options, told);
    scope = record.worklet;
    if (scope !== null) descriptors = scope.names[name];
    if (descriptors === undefined || (!record.closing && (scope.seat === null || scope.ended)))
      throw host.domException('InvalidStateError', `${told}AudioWorkletNode cannot be created: The node name '${name}' is not defined in AudioWorkletGlobalScope.`);
    checkNodeOptions(null, 2, 'max', 'speakers', asked.settings, told);
    checkWorkletPorts(asked, told);
    flat = [];
    for (index = 0; index < descriptors.length; index++) {
      append(flat, descriptors[index][1]);
      append(flat, descriptors[index][2]);
      append(flat, descriptors[index][3]);
      append(flat, descriptors[index][4] === 'a-rate' ? 1 : 0);
    }
    handle = host.workletMake(record.handle, asked.inputs, asked.outputs,
      asked.counts === undefined ? null : asked.counts, flat);
    node = keepNode(object, 'AudioWorkletNode', record, handle, 'worklet', asked.inputs, asked.outputs);
    applyOptions(node, asked.settings, told);
    addWorkletParams(node, descriptors, asked.data);
    node.tag = host.nodeTag(handle);
    node.paramMap = null;
    node.processorFailed = false;
    // A closed context has no scope any more: the node is made, and no processor comes.
    if (record.closing) {
      node.port = support.channel()[0];
      host.workletGone(record.handle, node.tag);
      return;
    }
    askProcessor(record, node, name, asked);
    host.workletStart(handle);
    record.sounding[node.tag] = node;
    if (scope.nodes === null) scope.nodes = support.weakSet();
    scope.nodes.add(object);
    if (!record.offline) sourceStarted(record);
  }

  // node.parameters: an AudioParamMap over the node's parameters, made when first read and the same object after.
  function parameterMap(receiver) {
    var node = needType(receiver, 'worklet');
    var object;
    if (node.paramMap !== null) return node.paramMap;
    object = create(host.prototype('AudioParamMap'));
    call(weakMapSet, records, object, { __proto__: null, kind: 'paramMap', node: node });
    host.brand(object, 'AudioParamMap');
    node.paramMap = object;
    return object;
  }

  // The place of a name among a node's parameters, or -1.
  function paramPlace(node, name) {
    var index;
    for (index = 0; index < node.names.length; index++)
      if (node.names[index] === name) return index;
    return -1;
  }

  // The name a get or a has of a map is given.
  function mapKey(receiver, given, key, method) {
    var record = need(receiver, 'paramMap');
    if (given < 1) throw new TypeError(`Failed to execute '${method}' on 'AudioParamMap': 1 argument required, but only 0 present.`);
    return paramPlace(record.node, `${key}`);
  }

  // forEach of a map: each parameter and its name, in the order they were registered.
  function mapForEach(receiver, given, callback, thisArg) {
    var node = need(receiver, 'paramMap').node;
    var index;
    if (given < 1) throw new TypeError("Failed to execute 'forEach' on 'AudioParamMap': 1 argument required, but only 0 present.");
    if (typeof callback !== 'function')
      throw new TypeError("Failed to execute 'forEach' on 'AudioParamMap': parameter 1 is not of type 'Function'.");
    for (index = 0; index < node.names.length; index++)
      call(callback, thisArg, node.params[index].object, node.names[index], receiver);
  }

  // The prototype of a map's iterators, made with the first one.
  var paramIteratorPrototype = null;

  // An iterator over a map: its keys, its values or its entries.
  function mapIterator(receiver, what) {
    var node = need(receiver, 'paramMap').node;
    var object;
    if (paramIteratorPrototype === null) {
      paramIteratorPrototype = create(host.iteratorPrototype);
      defineProperty(paramIteratorPrototype, 'next', { __proto__: null, value: ({ next() { return mapStep(this); } }).next,
        writable: true, enumerable: true, configurable: true });
      defineProperty(paramIteratorPrototype, host.symbolToStringTag,
        { __proto__: null, value: 'AudioParamMap Iterator', configurable: true });
    }
    object = create(paramIteratorPrototype);
    call(weakMapSet, records, object, { __proto__: null, kind: 'paramIterator', node: node, what: what, next: 0 });
    return object;
  }

  // next() of a map's iterator.
  function mapStep(receiver) {
    var state = need(receiver, 'paramIterator');
    var index = state.next;
    var value, pair;
    if (index >= state.node.names.length) return { value: undefined, done: true };
    state.next += 1;
    if (state.what === 'keys') value = state.node.names[index];
    else if (state.what === 'values') value = state.node.params[index].object;
    else {
      pair = [];
      append(pair, state.node.names[index]);
      append(pair, state.node.params[index].object);
      value = pair;
    }
    return { value: value, done: false };
  }

  // currentTime: the frames computed, which an AudioContext reads once a turn, so that one task sees one time.
  function timeNow(context) {
    var turn;
    if (context.offline) return host.contextFrame(context.handle) / context.rate;
    turn = host.livePosition(context.handle, 3);
    if (context.turn !== turn) {
      context.turn = turn;
      context.time = host.contextFrame(context.handle) / context.rate;
    }
    return context.time;
  }

  // getOutputTimestamp(): the context's time heard and the performance.now() of then; both 0 until something was.
  function timestamp(receiver) {
    var context = needOnline(receiver);
    var heard = host.livePosition(context.handle, 0);
    var at = 0;
    var now;
    if (heard > 0) {
      at = host.livePosition(context.handle, 2);
      now = timeNow(context);
      if (heard > now) heard = now;
    }
    return { contextTime: heard, performanceTime: at };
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
      runScript(from);
      runScript(to);
      return target;
    }
    if (to !== undefined && to.kind === 'param') {
      refused(host.connectParam(from.handle, output >>> 0, to.node.handle, to.index), told);
      runScript(from);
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

  // ---- AudioParam.

  // A double of WebIDL: a finite number.
  function timeOf(value, told) {
    var number = +value;
    if (number - number !== 0) throw new TypeError(`${told}The provided double value is non-finite.`);
    return number;
  }

  // A time of the schedule, which is not negative.
  function checkTime(time, told) {
    if (time < 0) throw new RangeError(`${told}The time provided (${time}) is negative.`);
  }

  // A time that has passed is now, on the context's clock.
  function fromNow(param, time) {
    var context = param.node.context;
    var now = host.contextFrame(context.handle) / context.rate;
    return time < now ? now : time;
  }

  // The exception of the schedule's answer to a change, unless it was made.
  function answered(answer, told) {
    if (answer === 0) return;
    if (answer === 1) throw host.domException('NotSupportedError', `${told}The change overlaps a value curve.`);
    if (answer === 2) throw new RangeError(`${told}The value or time provided is out of range.`);
    throw new TypeError(`${told}The provided value is non-finite.`);
  }

  // Makes a change of a parameter's schedule and gives the parameter back.
  function change(param, kind, value, time, constant, told) {
    answered(host.paramEvent(param.node.handle, param.index, kind, value, fromNow(param, time), constant), told);
    return param.object;
  }

  // The message's beginning of a method of AudioParam.
  function inParam(method) {
    return `Failed to execute '${method}' on 'AudioParam': `;
  }

  // Throws unless a method was given the arguments it needs.
  function needArguments(given, needed, told) {
    if (given < needed) throw new TypeError(`${told}${needed} arguments required, but only ${given} present.`);
  }

  // setValueAtTime, linearRampToValueAtTime and exponentialRampToValueAtTime: a value at a time.
  function valueAtTime(receiver, given, method, kind, value, time) {
    var told = inParam(method);
    var param = need(receiver, 'param');
    var number, when;
    needArguments(given, 2, told);
    number = floatOf(value, told);
    when = timeOf(time, told);
    if (kind === EXPONENTIAL && number === 0) throw new RangeError(`${told}The value provided is 0.`);
    checkTime(when, told);
    return change(param, kind, number, when, 0, told);
  }

  // setTargetAtTime(target, startTime, timeConstant).
  function targetAtTime(receiver, given, value, time, constant) {
    var told = inParam('setTargetAtTime');
    var param = need(receiver, 'param');
    var number, when, decay;
    needArguments(given, 3, told);
    number = floatOf(value, told);
    when = timeOf(time, told);
    decay = floatOf(constant, told);
    checkTime(when, told);
    if (decay < 0) throw new RangeError(`${told}The time constant provided (${decay}) is negative.`);
    return change(param, TARGET, number, when, decay, told);
  }

  // A sequence of numbers, taken with the value's own iterator, each made one by convert.
  function numberList(value, convert, told) {
    var list = [];
    var method, item;
    if (!isObject(value)) throw new TypeError(`${told}The provided value cannot be converted to a sequence.`);
    method = value[symbolIterator];
    if (method === undefined || method === null) throw new TypeError(`${told}The provided value cannot be converted to a sequence.`);
    for (item of value) append(list, convert(item, told));
    return list;
  }

  // A sequence of floats.
  function floatList(value, told) {
    return numberList(value, floatOf, told);
  }

  // A sequence of doubles.
  function doubleList(value, told) {
    return numberList(value, timeOf, told);
  }

  // setValueCurveAtTime(values, startTime, duration).
  function curveAtTime(receiver, given, values, time, duration) {
    var told = inParam('setValueCurveAtTime');
    var param = need(receiver, 'param');
    var list, when, span;
    needArguments(given, 3, told);
    list = floatList(values, told);
    when = timeOf(time, told);
    span = timeOf(duration, told);
    checkTime(when, told);
    if (span <= 0) throw new RangeError(`${told}The duration provided (${span}) is not positive.`);
    if (list.length < 2)
      throw host.domException('InvalidStateError', `${told}The curve needs at least 2 points, but has ${list.length}.`);
    answered(host.paramCurve(param.node.handle, param.index, list, fromNow(param, when), span), told);
    return param.object;
  }

  // cancelScheduledValues(cancelTime) and cancelAndHoldAtTime(cancelTime).
  function cancel(receiver, given, method, kind, time) {
    var told = inParam(method);
    var param = need(receiver, 'param');
    var when;
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    when = timeOf(time, told);
    checkTime(when, told);
    return change(param, kind, 0, when, 0, told);
  }

  // Gives the engine the rate of a parameter as its record has it.
  function giveRate(param) {
    host.paramRate(param.node.handle, param.index, param.rate === 'a-rate' ? 1 : 0);
  }

  // The value a parameter's info gives: 0 the default, 1 the least, 2 the most.
  function info(receiver, what) {
    var param = need(receiver, 'param');
    if (what === 1 && param.least !== undefined) return param.least;
    if (what === 2 && param.most !== undefined) return param.most;
    return host.paramInfo(param.node.handle, param.index, what);
  }

  // Puts the values into a node's parameters from a place on, or leaves them all as they were when a curve holds one
  // of them now.
  function writeValues(node, first, values, told) {
    var before = [];
    var index, undone, answer;
    for (index = 0; index < values.length; index++) {
      append(before, host.paramRead(node.handle, first + index));
      answer = host.paramWrite(node.handle, first + index, values[index]);
      if (answer === 0) continue;
      for (undone = 0; undone < index; undone++) host.paramWrite(node.handle, first + undone, before[undone]);
      answered(answer, told);
    }
  }

  // setPosition and setOrientation of a panner or of the listener: every argument is made a float before any is put.
  function setVector(node, first, given, values, told) {
    var floats = [];
    var index;
    needArguments(given, values.length, told);
    for (index = 0; index < values.length; index++) append(floats, floatOf(values[index], told));
    writeValues(node, first, floats, told);
  }

  // ---- AudioBuffer.

  // Gives a new object the record of a buffer of the engine's.
  function keepBuffer(object, handle, asked) {
    call(weakMapSet, records, object, {
      __proto__: null,
      kind: 'buffer',
      handle: handle,
      rate: asked.rate,
      channels: asked.channels,
      length: asked.length,
      data: create(null)
    });
    host.brand(object, 'AudioBuffer');
  }

  // Gives a new object the record of a new buffer of silence.
  function openBuffer(object, asked, told) {
    var handle;
    checkSizes(asked, told);
    handle = host.bufferOpen(asked.rate, asked.channels, asked.length);
    if (handle === null)
      throw host.domException('NotSupportedError', `${told}A buffer of ${asked.length} frames cannot be allocated.`);
    keepBuffer(object, handle, asked);
  }

  // new AudioBuffer(options).
  function newBuffer(object, given, options) {
    var told = "Failed to construct 'AudioBuffer': ";
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    if (options !== undefined && options !== null && !isObject(options))
      throw new TypeError(`${told}The provided value is not of type 'AudioBufferOptions'.`);
    openBuffer(object, sizeOptions(options, 'AudioBufferOptions', told), told);
  }

  // context.createBuffer(channels, length, rate).
  function createBuffer(receiver, given, channels, length, rate) {
    var told = "Failed to execute 'createBuffer' on 'BaseAudioContext': ";
    var asked, object;
    need(receiver, 'context');
    needArguments(given, 3, told);
    asked = { __proto__: null, channels: channels >>> 0, length: length >>> 0, rate: floatOf(rate, told) };
    object = create(host.prototype('AudioBuffer'));
    openBuffer(object, asked, told);
    return object;
  }

  // buffer.getChannelData(channel): the same array of the channel each time.
  function getChannelData(receiver, given, number) {
    var told = "Failed to execute 'getChannelData' on 'AudioBuffer': ";
    var buffer = need(receiver, 'buffer');
    var channel;
    needArguments(given, 1, told);
    channel = number >>> 0;
    if (channel >= buffer.channels)
      throw host.domException('IndexSizeError', `${told}The channel index (${channel}) is not less than the number of channels (${buffer.channels}).`);
    if (buffer.data[channel] === undefined) buffer.data[channel] = host.bufferChannel(buffer.handle, channel);
    return buffer.data[channel];
  }

  // buffer.copyFromChannel(array, channel, start) and copyToChannel: the two ways of one copy.  A channel whose bytes
  // the page transferred away copies nothing.
  function copyChannel(receiver, given, method, array, number, start, toBuffer) {
    var told = `Failed to execute '${method}' on 'AudioBuffer': `;
    var buffer = need(receiver, 'buffer');
    var channel, from, held;
    needArguments(given, 2, told);
    if (host.floatsLength(array) < 0) throw new TypeError(`${told}parameter 1 is not of type 'Float32Array'.`);
    channel = number >>> 0;
    from = start === undefined ? 0 : start >>> 0;
    if (channel >= buffer.channels)
      throw host.domException('IndexSizeError', `${told}The channel index (${channel}) is not less than the number of channels (${buffer.channels}).`);
    held = buffer.data[channel];
    if (held !== undefined && host.floatsLength(held) === 0) return;
    host.bufferCopy(buffer.handle, channel, array, from, toBuffer);
  }

  // ---- decodeAudioData.

  // A callback of decodeAudioData: a function, or nothing.
  function callbackOf(value, number, told) {
    if (value === undefined || value === null) return undefined;
    if (typeof value !== 'function') throw new TypeError(`${told}parameter ${number} is not of type 'Function'.`);
    return value;
  }

  // context.decodeAudioData(audioData, success, failure): the bytes are taken at once, which detaches the buffer, and
  // decoded on a thread of the engine's; the promise and the callbacks hear of the end in a task.
  function decodeAudioData(receiver, given, data, success, failure) {
    return new support.Promise(function (resolve, reject) {
      var told = "Failed to execute 'decodeAudioData' on 'BaseAudioContext': ";
      var context = need(receiver, 'context');
      var waiting, number, error;
      needArguments(given, 1, told);
      waiting = {
        __proto__: null,
        resolve: resolve,
        reject: reject,
        success: callbackOf(success, 2, told),
        failure: callbackOf(failure, 3, told),
        by: support.incumbent()
      };
      if (!context.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
      number = host.decodeStart(context.rate, data);
      if (number < 0) throw new TypeError(`${told}parameter 1 is not of type 'ArrayBuffer'.`);
      if (number === 0) {
        error = host.domException('DataCloneError', `${told}Cannot decode detached ArrayBuffer`);
        reject(error);
        if (waiting.failure !== undefined) support.post(function () { support.callAs(waiting.by, waiting.failure, undefined, error); });
        return;
      }
      decodings[number] = waiting;
    });
  }

  // The task of a decoding that ended: the buffer it came to, or an EncodingError; the promise, then the callback.
  function decoded(number) {
    var waiting = decodings[number];
    var handle, object, error;
    if (waiting === undefined) return;
    handle = host.decodeTake(number);
    if (handle === undefined) return;
    delete decodings[number];
    if (handle === null) {
      error = host.domException('EncodingError', "Failed to execute 'decodeAudioData' on 'BaseAudioContext': Unable to decode audio data");
      waiting.reject(error);
      if (waiting.failure !== undefined) support.callAs(waiting.by, waiting.failure, undefined, error);
      return;
    }
    object = create(host.prototype('AudioBuffer'));
    keepBuffer(object, handle, {
      __proto__: null,
      rate: host.bufferInfo(handle, 0),
      channels: host.bufferInfo(handle, 1),
      length: host.bufferInfo(handle, 2)
    });
    waiting.resolve(object);
    if (waiting.success !== undefined) support.callAs(waiting.by, waiting.success, undefined, object);
  }

  // ---- Offline rendering.

  // Tells a context's object of an event of a type.
  function tell(context, type) {
    support.fireAt(context.object, support.makeEvent(type), type);
  }

  // Ends the sources that ended, in their order; one that has ended no longer stays with its context.  A script
  // processor ends when it has no connection left, silently, and stays if one was made again meanwhile.
  function endSources(context) {
    var tag, node;
    for (;;) {
      tag = host.takeEnded(context.handle);
      if (tag === 0) break;
      node = context.sounding[tag];
      if (node === undefined) continue;
      // A worklet's node that nothing active enters only leaves the list; it has no ended event.
      if (node.type === 'worklet') {
        delete context.sounding[tag];
        continue;
      }
      if (node.type === 'script') {
        if (host.scriptStart(node.handle) === 0) delete context.sounding[tag];
        continue;
      }
      delete context.sounding[tag];
      support.fireAt(node.object, support.makeEvent('ended'), 'ended');
    }
  }

  // The stop a context was asked for: it is suspended at its frame and the promise of that frame is kept.
  function deliverStop(context) {
    var frame = host.contextFrame(context.handle);
    var resolve = context.stops[frame];
    delete context.stops[frame];
    context.state = 'suspended';
    if (resolve !== undefined) resolve();
    tell(context, 'statechange');
  }

  // The end of a context's computing: closed, the promise kept with the buffer, then statechange and complete.
  function deliverEnd(context) {
    var object = create(host.prototype('AudioBuffer'));
    var resolve = context.resolve;
    delete busy[context.number];
    keepBuffer(object, context.rendered, context);
    context.rendered = null;
    context.resolve = null;
    context.state = 'closed';
    resolve(object);
    afterReactions(context, function () {
      tell(context, 'statechange');
      support.fireAt(context.object, host.completionEvent({ __proto__: null, renderedBuffer: object }), 'complete');
    });
  }

  // A task of the engine's news of a context: the sources' ends first, then the blocks of the script processors, then
  // a stop or the end, which wait while a block still waits.
  function deliver(context, bits) {
    context.turn = undefined;
    endSources(context);
    if (deliverBlocks(context)) {
      deliverLater(context, bits);
      hold(context);
      return;
    }
    if (bits & NEWS_SUSPENDED) deliverStop(context);
    if (bits & NEWS_COMPLETE) deliverEnd(context);
    hold(context);
  }

  // ---- The script processors.

  // Makes a script processor's object over a new node: blocks of size frames, so many channels in and out.
  function openScript(object, context, size, inputs, outputs) {
    var handle = host.scriptMake(context.handle, size, inputs, outputs, context.offline ? 1 : 0);
    var node = keepNode(object, 'ScriptProcessorNode', context, handle, 'script', 1, 1);
    node.count = inputs === 0 ? 1 : inputs;
    node.mode = 'explicit';
    node.limits = { __proto__: null, fixed: node.count };
    node.size = size;
    node.scriptInputs = inputs;
    node.scriptOutputs = outputs;
    node.tag = host.nodeTag(handle);
    node.input = null;
    node.output = null;
  }

  // context.createScriptProcessor(size, inputs, outputs): a size of 0 is the engine's own of 2048.
  function createScriptProcessor(receiver, size, inputs, outputs) {
    var told = "Failed to execute 'createScriptProcessor' on 'BaseAudioContext': ";
    var context = need(receiver, 'context');
    var block = size === undefined ? 0 : size >>> 0;
    var into = inputs === undefined ? 2 : inputs >>> 0;
    var out = outputs === undefined ? 2 : outputs >>> 0;
    var object;
    if (block === 0) block = 2048;
    if (block < 256 || block > 16384 || (block & (block - 1)) !== 0)
      throw host.domException('IndexSizeError', `${told}The buffer size (${block}) is not a power of two from 256 to 16384.`);
    if (into === 0 && out === 0)
      throw host.domException('IndexSizeError', `${told}The number of input channels and of output channels cannot both be 0.`);
    if (into > 32 || out > 32)
      throw host.domException('NotSupportedError', `${told}The number of channels (${into} in, ${out} out) is greater than the maximum (32).`);
    object = create(host.prototype('ScriptProcessorNode'));
    openScript(object, context, block, into, out);
    return object;
  }

  // Runs a script processor that has a connection, which its context keeps from then on, so that a page that lets it
  // go still hears it.
  function runScript(node) {
    var context;
    if (node.type !== 'script' || host.scriptStart(node.handle) !== 1) return;
    context = node.context;
    context.sounding[node.tag] = node;
    if (context.offline) return;
    computeLater(context);
    hold(context);
  }

  // The buffer of one side of a processor's blocks, one channel where it has none; a new one when the page took the
  // bytes of the last one away.
  function blockBuffer(node, held, channels) {
    var told = "Failed to run 'audioprocess': ";
    var object;
    if (held !== null && !transferredAway(held.record)) return held;
    object = create(host.prototype('AudioBuffer'));
    openBuffer(object, { __proto__: null, channels: channels === 0 ? 1 : channels, length: node.size, rate: node.context.rate }, told);
    return { __proto__: null, object: object, record: call(weakMapGet, records, object) };
  }

  // Hands one waiting block of a processor to its script and gives its answer, silence where the script wrote
  // nothing.  A block taken is always answered.
  function deliverBlock(node) {
    var block;
    node.input = blockBuffer(node, node.input, node.scriptInputs);
    node.output = blockBuffer(node, node.output, node.scriptOutputs);
    block = host.scriptTake(node.handle, node.input.record.handle, node.output.record.handle);
    if (block === null) return;
    try {
      support.fireAt(node.object, host.processingEvent({ __proto__: null, playbackTime: block[1],
        inputBuffer: node.input.object, outputBuffer: node.output.object }), 'audioprocess');
    } finally {
      host.scriptAnswer(node.handle, block[0], node.output.record.handle);
    }
  }

  // Hands the waiting blocks to their scripts, the earliest due first, at most as many as there are processors, so
  // that a slow script leaves the page its other tasks; says whether blocks still wait.  A context closed hands none.
  function deliverBlocks(context) {
    var count = 0;
    var tag, node;
    if (!context.offline && (context.closing || context.state === 'closed')) return false;
    for (tag in context.sounding)
      if (context.sounding[tag].type === 'script') count++;
    if (count === 0) return false;
    for (; count > 0; count--) {
      tag = host.scriptWaiting(context.handle);
      if (tag === 0) return false;
      node = context.sounding[tag];
      if (node === undefined) return false;
      deliverBlock(node);
    }
    return host.scriptWaiting(context.handle) !== 0;
  }

  // A later task that goes on with the blocks and with what waits for them; only one is waiting at a time.
  function deliverLater(context, bits) {
    context.kept |= bits;
    if (context.posted) return;
    context.posted = true;
    context.support.post(function () {
      var kept = context.kept;
      context.posted = false;
      context.kept = 0;
      deliver(context, kept);
    });
  }

  // context.startRendering(): the context's frames computed on a thread of the engine's into a new buffer, which the
  // promise is kept with when the computing is done.
  function startRendering(receiver) {
    return new support.Promise(function (resolve) {
      var told = "Failed to execute 'startRendering' on 'OfflineAudioContext': ";
      var context = needOffline(receiver);
      var handle;
      if (context.started) throw host.domException('InvalidStateError', `${told}cannot call startRendering more than once.`);
      if (!host.attached()) throw host.domException('InvalidStateError', `${told}The document is not fully active.`);
      handle = host.bufferOpen(context.rate, context.channels, context.length);
      if (handle === null || host.offlineStart(context.handle, handle) !== 0)
        throw host.domException('NotSupportedError', `${told}The result of ${context.length} frames cannot be computed.`);
      context.started = true;
      context.resolve = resolve;
      context.rendered = handle;
      context.state = 'running';
      busy[context.number] = context;
      support.post(function () { tell(context, 'statechange'); });
    });
  }

  // context.suspend(time): asks for a stop before the quantum the time falls in or starts, rounded up to a quantum;
  // the promise is kept when the context stops there.
  function suspend(receiver, given, time) {
    return new support.Promise(function (resolve) {
      var told = "Failed to execute 'suspend' on 'OfflineAudioContext': ";
      var context = needOffline(receiver);
      var when, at, rest, frame;
      needArguments(given, 1, told);
      when = timeOf(time, told);
      if (when < 0) throw new TypeError(`${told}The time provided (${when}) is negative.`);
      at = when * context.rate;
      rest = at % 128;
      // A time that is a quantum's start but for the rounding of the product stays at it.
      frame = rest <= 0.000001 ? at - rest : at - rest + 128;
      if (context.state === 'closed' || !(frame < context.length))
        throw host.domException('InvalidStateError', `${told}The suspend time (${when}) is past the end of the rendering.`);
      if (host.offlineSuspend(context.handle, frame) !== 0)
        throw host.domException('InvalidStateError', `${told}Cannot schedule a suspend at frame ${frame}.`);
      context.stops[frame] = resolve;
    });
  }

  // context.resume(): goes on from a stop; a context that is not stopped is left as it is.
  function resume(receiver) {
    return new support.Promise(function (resolve) {
      var told = "Failed to execute 'resume' on 'OfflineAudioContext': ";
      var context = needOffline(receiver);
      if (!context.started || context.state === 'closed')
        throw host.domException('InvalidStateError', `${told}The context is not rendering.`);
      if (context.state !== 'suspended') {
        resolve();
        return;
      }
      if (host.offlineResume(context.handle) !== 0)
        throw host.domException('InvalidStateError', `${told}The context cannot be resumed.`);
      context.state = 'running';
      support.post(function () {
        resolve();
        tell(context, 'statechange');
      });
    });
  }

  // ---- The sources.

  // start() of a source: the times as numbers, none of them negative, and only once.  A source that will sound stays
  // with its context, so that it is still there when it ends.
  function startSource(node, when, offset, duration, told) {
    var start = when === undefined ? 0 : timeOf(when, told);
    var from = offset === undefined ? 0 : timeOf(offset, told);
    var span = duration === undefined ? -1 : timeOf(duration, told);
    if (start < 0) throw new RangeError(`${told}The start time provided (${start}) is negative.`);
    if (from < 0) throw new RangeError(`${told}The offset provided (${from}) is negative.`);
    if (duration !== undefined && span < 0) throw new RangeError(`${told}The duration provided (${span}) is negative.`);
    if (host.sourceStart(node.handle, start, from, span) !== 0)
      throw host.domException('InvalidStateError', `${told}A source cannot be started more than once.`);
    node.context.sounding[host.nodeTag(node.handle)] = node;
    if (!node.context.offline) sourceStarted(node.context);
  }

  // A source of an AudioContext was started: it runs the context if it may, and is computed after this task.
  function sourceStarted(context) {
    consider(context);
    computeLater(context);
    hold(context);
  }

  // stop() of any source.
  function stopSource(receiver, when) {
    var told = "Failed to execute 'stop' on 'AudioScheduledSourceNode': ";
    var node = needSource(receiver);
    var time = when === undefined ? 0 : timeOf(when, told);
    if (time < 0) throw new RangeError(`${told}The stop time provided (${time}) is negative.`);
    if (host.sourceStop(node.handle, time) !== 0)
      throw host.domException('InvalidStateError', `${told}A source that was not started cannot be stopped.`);
  }

  // ---- AudioBufferSourceNode.

  // Makes a buffer source's object out of one that has its prototype.
  function openBufferSource(object, context) {
    var node = keepNode(object, 'AudioBufferSourceNode', context, host.nodeOpen(context.handle, BUFFER_SOURCE), 'buffer', 0, 1);
    node.buffer = null;
    node.bufferSet = false;
    node.loop = false;
    node.loopStart = 0;
    node.loopEnd = 0;
    addParam(node).fixedRate = true;
    addParam(node).fixedRate = true;
    return node;
  }

  // The record of a value that is an AudioBuffer, or null for none; another value is a TypeError.
  function bufferOf(value, told) {
    var buffer;
    if (value === null || value === undefined) return null;
    buffer = call(weakMapGet, records, value);
    if (buffer === undefined || buffer.kind !== 'buffer') throw new TypeError(`${told}Failed to convert value to 'AudioBuffer'.`);
    return buffer;
  }

  // Gives a buffer source its buffer: a buffer that is not null may be set once.
  function setBuffer(node, value, told) {
    var buffer = bufferOf(value, told);
    if (buffer !== null) {
      if (node.bufferSet)
        throw host.domException('InvalidStateError', `${told}Cannot set the buffer to non-null after it has been set to a non-null value.`);
      node.bufferSet = true;
    }
    host.sourceBuffer(node.handle, buffer === null ? null : buffer.handle);
    node.buffer = buffer === null ? null : value;
  }

  // Gives the graph a buffer source's loop as its record has it.
  function setLoop(node) {
    host.sourceLoop(node.handle, node.loop, node.loopStart, node.loopEnd);
  }

  // A double member of a node's options, or undefined when the options do not give it.
  function doubleMember(value, name, told) {
    var member;
    if (value === undefined || value === null) return undefined;
    member = value[name];
    if (member === undefined) return undefined;
    return timeOf(member, `${told}Failed to read the '${name}' property: `);
  }

  // new AudioBufferSourceNode(context, options), whose members are read in the order of their names.
  function newBufferSource(object, given, context, options) {
    var told = "Failed to construct 'AudioBufferSourceNode': ";
    var record = constructorArguments(given, context, options, told);
    var buffer, detune, loop, loopEnd, loopStart, rate, node;
    if (options !== undefined && options !== null) buffer = options.buffer;
    if (buffer !== undefined) bufferOf(buffer, `${told}Failed to read the 'buffer' property: `);
    detune = floatMember(options, 'detune', told);
    if (options !== undefined && options !== null) loop = options.loop;
    loopEnd = doubleMember(options, 'loopEnd', told);
    loopStart = doubleMember(options, 'loopStart', told);
    rate = floatMember(options, 'playbackRate', told);
    node = openBufferSource(object, record);
    if (buffer !== undefined) setBuffer(node, buffer, told);
    if (rate !== undefined) host.paramWrite(node.handle, 0, rate);
    if (detune !== undefined) host.paramWrite(node.handle, 1, detune);
    if (loop !== undefined) node.loop = !!loop;
    if (loopStart !== undefined) node.loopStart = loopStart;
    if (loopEnd !== undefined) node.loopEnd = loopEnd;
    setLoop(node);
  }

  // ---- OscillatorNode and PeriodicWave.

  // Makes an oscillator's object out of one that has its prototype; the graph starts it with a sine.
  function openOscillator(object, context) {
    var node = keepNode(object, 'OscillatorNode', context, host.nodeOpen(context.handle, OSCILLATOR), 'oscillator', 0, 1);
    var frequency = addParam(node);
    var detune = addParam(node);
    frequency.least = -context.rate / 2;
    frequency.most = context.rate / 2;
    detune.least = -DETUNE_MOST;
    detune.most = DETUNE_MOST;
    node.shape = 'sine';
    return node;
  }

  // Gives an oscillator one of the four shapes; a context keeps each wave it made.
  function setShape(node, shape) {
    var context = node.context;
    if (context.shapes[shape] === undefined) context.shapes[shape] = host.waveShape(context.rate, SHAPES[shape]);
    host.sourceWave(node.handle, context.shapes[shape]);
    node.shape = shape;
  }

  // The record of a value that is a PeriodicWave, or a TypeError.
  function waveOf(value, told) {
    var wave = call(weakMapGet, records, value);
    if (wave === undefined || wave.kind !== 'wave') throw new TypeError(`${told}The value provided is not of type 'PeriodicWave'.`);
    return wave;
  }

  // Throws unless a wave is of the context.
  function checkWaveContext(wave, context, told) {
    if (wave.context !== context)
      throw host.domException('InvalidAccessError', `${told}The PeriodicWave was made by another context.`);
  }

  // Gives an oscillator a PeriodicWave.
  function setWave(node, wave) {
    host.sourceWave(node.handle, wave.handle);
    node.shape = 'custom';
  }

  // new OscillatorNode(context, options), whose own members are read after AudioNodeOptions' in the order of their
  // names.  A periodicWave is used whatever the type says.
  function newOscillator(object, given, context, options) {
    var told = "Failed to construct 'OscillatorNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var detune = floatMember(options, 'detune', told);
    var frequency = floatMember(options, 'frequency', told);
    var wave, type, member, node;
    if (options !== undefined && options !== null) member = options.periodicWave;
    if (member !== undefined) wave = waveOf(member, `${told}Failed to read the 'periodicWave' property: `);
    member = undefined;
    if (options !== undefined && options !== null) member = options.type;
    type = member === undefined ? 'sine' : enumOf(member, TYPES, 'OscillatorType', told);
    if (wave === undefined && type === 'custom')
      throw host.domException('InvalidStateError', `${told}A PeriodicWave is required for the type 'custom'.`);
    if (wave !== undefined) checkWaveContext(wave, record, told);
    node = openOscillator(object, record);
    applyOptions(node, settings, told);
    if (frequency !== undefined) host.paramWrite(node.handle, 0, frequency);
    if (detune !== undefined) host.paramWrite(node.handle, 1, detune);
    if (wave !== undefined) setWave(node, wave);
    else if (type !== 'sine') setShape(node, type);
  }

  // A list of the group's own of count zeros.
  function zeros(count) {
    var list = [];
    var index;
    for (index = 0; index < count; index++) append(list, 0);
    return list;
  }

  // Gives a new object the record of a new wave of coefficients.  With neither list it is a sine; a list that is not
  // given is of zeros.
  function openWave(object, context, real, imaginary, disable, told) {
    var handle;
    if (real === undefined && imaginary === undefined) {
      real = zeros(2);
      imaginary = zeros(1);
      append(imaginary, 1);
    }
    if (real === undefined) real = zeros(imaginary.length);
    if (imaginary === undefined) imaginary = zeros(real.length);
    if (real.length !== imaginary.length)
      throw host.domException('IndexSizeError', `${told}The length of the real array (${real.length}) differs from that of the imaginary one (${imaginary.length}).`);
    if (real.length < 2)
      throw host.domException('IndexSizeError', `${told}The length of the arrays (${real.length}) is less than 2.`);
    handle = host.waveCustom(context.rate, real, imaginary, !disable);
    call(weakMapSet, records, object, { __proto__: null, kind: 'wave', handle: handle, context: context });
    host.brand(object, 'PeriodicWave');
  }

  // new PeriodicWave(context, options): the constraints' member first, then the two lists in the order of their names.
  function newWave(object, given, context, options) {
    var told = "Failed to construct 'PeriodicWave': ";
    var record = constructorArguments(given, context, options, told);
    var disable = false;
    var real, imaginary, member;
    if (options !== undefined && options !== null) {
      disable = !!options.disableNormalization;
      member = options.imag;
      if (member !== undefined) imaginary = floatList(member, told);
      member = options.real;
      if (member !== undefined) real = floatList(member, told);
    }
    openWave(object, record, real, imaginary, disable, told);
  }

  // context.createPeriodicWave(real, imag, constraints).
  function createPeriodicWave(receiver, given, real, imaginary, constraints) {
    var told = "Failed to execute 'createPeriodicWave' on 'BaseAudioContext': ";
    var context = need(receiver, 'context');
    var disable = false;
    var first, second, object;
    needArguments(given, 2, told);
    first = floatList(real, told);
    second = floatList(imaginary, told);
    if (constraints !== undefined && constraints !== null) {
      if (!isObject(constraints)) throw new TypeError(`${told}parameter 3 is not of type 'PeriodicWaveConstraints'.`);
      disable = !!constraints.disableNormalization;
    }
    object = create(host.prototype('PeriodicWave'));
    openWave(object, context, first, second, disable, told);
    return object;
  }

  // ---- The nodes that shape sound.

  // The record of a new node of a kind host.nodeMake makes, over an object that has its prototype.  setting is a delay's
  // longest delay in seconds, 0 for the others.
  function openNode(object, context, name, type, kind, inputs, outputs, setting) {
    var handle = host.nodeMake(context.handle, kind, inputs, outputs, setting);
    return keepNode(object, name, context, handle, type, inputs, outputs);
  }

  // A member of a node's options, or undefined when there are none.
  function memberOf(value, name) {
    if (value === undefined || value === null) return undefined;
    return value[name];
  }

  // Throws unless a longest delay is a number of seconds above 0 and below 180.
  function checkLongest(longest, told) {
    if (!(longest > 0 && longest < 180))
      throw host.domException('NotSupportedError', `${told}The maximum delay time provided (${longest}) is outside the range (0, 180).`);
  }

  // Makes a delay node's object, whose delayTime is up to its longest.
  function openDelay(object, context, longest) {
    var node = openNode(object, context, 'DelayNode', 'delay', DELAY, 1, 1, longest);
    addParam(node).most = host.single(longest);
    return node;
  }

  // new DelayNode(context, options).
  function newDelay(object, given, context, options) {
    var told = "Failed to construct 'DelayNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var time = floatMember(options, 'delayTime', told);
    var longest = doubleMember(options, 'maxDelayTime', told);
    var node;
    if (longest === undefined) longest = 1;
    checkLongest(longest, told);
    checkNodeOptions(null, 2, 'max', 'speakers', settings, told);
    node = openDelay(object, record, longest);
    applyOptions(node, settings, told);
    if (time !== undefined) host.paramWrite(node.handle, 0, time);
  }

  // Throws unless a number of outputs of a splitter or of inputs of a merger is within 1 to 32.
  function checkPorts(count, told) {
    if (count < 1 || count > 32)
      throw host.domException('IndexSizeError', `${told}The number of channels provided (${count}) is outside the range [1, 32].`);
  }

  // A number of ports a node's options name, or 6 when they name none.
  function portsOf(options, name) {
    var member = memberOf(options, name);
    return member === undefined ? 6 : member >>> 0;
  }

  // The channel settings a splitter of that many outputs holds to.
  function splitterLimits(outputs) {
    return { __proto__: null, count: outputs, mode: 'explicit', how: 'discrete' };
  }

  // Makes a channel splitter's object.
  function openSplitter(object, context, outputs) {
    var node = openNode(object, context, 'ChannelSplitterNode', 'splitter', SPLITTER, 1, outputs, 0);
    node.count = outputs;
    node.mode = 'explicit';
    node.how = 'discrete';
    node.limits = splitterLimits(outputs);
    return node;
  }

  // Makes a channel merger's object.
  function openMerger(object, context, inputs) {
    var node = openNode(object, context, 'ChannelMergerNode', 'merger', MERGER, inputs, 1, 0);
    node.count = 1;
    node.mode = 'explicit';
    node.limits = MERGER_LIMITS;
    return node;
  }

  // new ChannelSplitterNode(context, options).
  function newSplitter(object, given, context, options) {
    var told = "Failed to construct 'ChannelSplitterNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var outputs = portsOf(options, 'numberOfOutputs');
    checkPorts(outputs, told);
    checkNodeOptions(splitterLimits(outputs), outputs, 'explicit', 'discrete', settings, told);
    applyOptions(openSplitter(object, record, outputs), settings, told);
  }

  // new ChannelMergerNode(context, options).
  function newMerger(object, given, context, options) {
    var told = "Failed to construct 'ChannelMergerNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var inputs = portsOf(options, 'numberOfInputs');
    checkPorts(inputs, told);
    checkNodeOptions(MERGER_LIMITS, 1, 'explicit', 'speakers', settings, told);
    applyOptions(openMerger(object, record, inputs), settings, told);
  }

  // Makes a stereo panner's object.
  function openStereoPanner(object, context) {
    var node = openNode(object, context, 'StereoPannerNode', 'stereoPanner', STEREO_PANNER, 1, 1, 0);
    node.mode = 'clamped-max';
    node.limits = PANNER_LIMITS;
    addParam(node);
    return node;
  }

  // new StereoPannerNode(context, options).
  function newStereoPanner(object, given, context, options) {
    var told = "Failed to construct 'StereoPannerNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var pan = floatMember(options, 'pan', told);
    var node;
    checkNodeOptions(PANNER_LIMITS, 2, 'clamped-max', 'speakers', settings, told);
    node = openStereoPanner(object, record);
    applyOptions(node, settings, told);
    if (pan !== undefined) host.paramWrite(node.handle, 0, pan);
  }

  // Makes a media element source's object over a media element, whose sound goes into the context's graph from now on.
  // An element's sound is taken once, by whatever context.
  function openMedia(object, context, element, told) {
    var taken = `${told}HTMLMediaElement already connected previously to a different MediaElementSourceNode.`;
    var handle, node;
    if (call(weakMapGet, taps, element) !== undefined) throw host.domException('InvalidStateError', taken);
    handle = host.mediaMake(context.handle, element);
    if (handle === MEDIA_OTHER) throw new TypeError(`${told}The provided value is not of type 'HTMLMediaElement'.`);
    if (handle === MEDIA_TAKEN) throw host.domException('InvalidStateError', taken);
    node = keepNode(object, 'MediaElementAudioSourceNode', context, handle, 'media', 0, 1);
    node.element = element;
    call(weakMapSet, taps, element, node);
    return node;
  }

  // context.createMediaElementSource(element) of an AudioContext.
  function createMediaSource(receiver, given, element) {
    var told = "Failed to execute 'createMediaElementSource' on 'AudioContext': ";
    var context = needOnline(receiver);
    var object;
    needArguments(given, 1, told);
    object = create(host.prototype('MediaElementAudioSourceNode'));
    openMedia(object, context, element, told);
    return object;
  }

  // new MediaElementAudioSourceNode(context, options), whose context is an AudioContext.
  function newMedia(object, given, context, options) {
    var told = "Failed to construct 'MediaElementAudioSourceNode': ";
    var record, element;
    needArguments(given, 2, told);
    record = constructorArguments(given, context, options, told);
    if (record.offline) throw new TypeError(`${told}parameter 1 is not of type 'AudioContext'.`);
    element = memberOf(options, 'mediaElement');
    if (element === undefined)
      throw new TypeError(`${told}Failed to read the 'mediaElement' property from 'MediaElementAudioSourceOptions': Required member is undefined.`);
    openMedia(object, record, element, told);
  }

  // The settings of a new panner, in the form the checks and the engine take them.
  function pannerSettings() {
    return {
      __proto__: null,
      distanceModel: 'inverse',
      refDistance: 1,
      maxDistance: 10000,
      rolloffFactor: 1,
      coneInnerAngle: 360,
      coneOuterAngle: 360,
      coneOuterGain: 0
    };
  }

  // Throws unless a panner may have these settings.
  function checkPanner(settings, told) {
    if (settings.refDistance < 0)
      throw new RangeError(`${told}The reference distance provided (${settings.refDistance}) is negative.`);
    if (!(settings.maxDistance > 0))
      throw new RangeError(`${told}The maximum distance provided (${settings.maxDistance}) is not positive.`);
    if (settings.rolloffFactor < 0)
      throw new RangeError(`${told}The rolloff factor provided (${settings.rolloffFactor}) is negative.`);
    if (!(settings.coneOuterGain >= 0 && settings.coneOuterGain <= 1))
      throw host.domException('InvalidStateError',
        `${told}The outer cone gain provided (${settings.coneOuterGain}) is outside the range [0, 1].`);
  }

  // Gives a panner checked settings: to the engine at once, then to its record.
  function givePanner(node, settings) {
    host.pannerSet(node.handle, DISTANCES[settings.distanceModel], settings.refDistance, settings.maxDistance,
      settings.rolloffFactor, settings.coneInnerAngle, settings.coneOuterAngle, settings.coneOuterGain);
    node.distanceModel = settings.distanceModel;
    node.refDistance = settings.refDistance;
    node.maxDistance = settings.maxDistance;
    node.rolloffFactor = settings.rolloffFactor;
    node.coneInnerAngle = settings.coneInnerAngle;
    node.coneOuterAngle = settings.coneOuterAngle;
    node.coneOuterGain = settings.coneOuterGain;
  }

  // Changes one setting of a panner, if the panner may have the settings with it.
  function changePanner(node, name, value, told) {
    var settings = {
      __proto__: null,
      distanceModel: node.distanceModel,
      refDistance: node.refDistance,
      maxDistance: node.maxDistance,
      rolloffFactor: node.rolloffFactor,
      coneInnerAngle: node.coneInnerAngle,
      coneOuterAngle: node.coneOuterAngle,
      coneOuterGain: node.coneOuterGain
    };
    settings[name] = value;
    checkPanner(settings, told);
    givePanner(node, settings);
  }

  // Sets the panning model of a panner.  While it is 'HRTF' the engine computes its parameters once a quantum, and
  // their automationRate stays what the page set.
  function setPanning(node, model) {
    var index;
    node.panningModel = model;
    for (index = 0; index < PANNER_PARAMS; index++) {
      if (model === 'HRTF') host.paramRate(node.handle, index, 0);
      else giveRate(node.params[index]);
    }
  }

  // Makes a panner's object: its position and orientation, and the settings of a new one.
  function openPanner(object, context) {
    var node = openNode(object, context, 'PannerNode', 'panner', PANNER, 1, 1, 0);
    var settings = pannerSettings();
    var index;
    node.mode = 'clamped-max';
    node.limits = PANNER_LIMITS;
    for (index = 0; index < PANNER_PARAMS; index++) addParam(node);
    node.panningModel = 'equalpower';
    node.distanceModel = settings.distanceModel;
    node.refDistance = settings.refDistance;
    node.maxDistance = settings.maxDistance;
    node.rolloffFactor = settings.rolloffFactor;
    node.coneInnerAngle = settings.coneInnerAngle;
    node.coneOuterAngle = settings.coneOuterAngle;
    node.coneOuterGain = settings.coneOuterGain;
    return node;
  }

  // A member of a node's options of one of the enumerations, or undefined when the options do not give it.
  function enumMember(options, name, table, type, told) {
    var member = memberOf(options, name);
    if (member === undefined) return undefined;
    return enumOf(member, table, type, told);
  }

  // new PannerNode(context, options), whose own members are read after AudioNodeOptions' in the order of their names,
  // and checked together.
  function newPanner(object, given, context, options) {
    var told = "Failed to construct 'PannerNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var inner = doubleMember(options, 'coneInnerAngle', told);
    var outer = doubleMember(options, 'coneOuterAngle', told);
    var outerGain = doubleMember(options, 'coneOuterGain', told);
    var distance = enumMember(options, 'distanceModel', DISTANCES, 'DistanceModelType', told);
    var most = doubleMember(options, 'maxDistance', told);
    var facingX = floatMember(options, 'orientationX', told);
    var facingY = floatMember(options, 'orientationY', told);
    var facingZ = floatMember(options, 'orientationZ', told);
    var panning = enumMember(options, 'panningModel', PANNINGS, 'PanningModelType', told);
    var atX = floatMember(options, 'positionX', told);
    var atY = floatMember(options, 'positionY', told);
    var atZ = floatMember(options, 'positionZ', told);
    var reference = doubleMember(options, 'refDistance', told);
    var rolloff = doubleMember(options, 'rolloffFactor', told);
    var places = [atX, atY, atZ, facingX, facingY, facingZ];
    var asked = pannerSettings();
    var node, index;
    if (inner !== undefined) asked.coneInnerAngle = inner;
    if (outer !== undefined) asked.coneOuterAngle = outer;
    if (outerGain !== undefined) asked.coneOuterGain = outerGain;
    if (distance !== undefined) asked.distanceModel = distance;
    if (most !== undefined) asked.maxDistance = most;
    if (reference !== undefined) asked.refDistance = reference;
    if (rolloff !== undefined) asked.rolloffFactor = rolloff;
    checkPanner(asked, told);
    checkNodeOptions(PANNER_LIMITS, 2, 'clamped-max', 'speakers', settings, told);
    node = openPanner(object, record);
    applyOptions(node, settings, told);
    givePanner(node, asked);
    for (index = 0; index < PANNER_PARAMS; index++)
      if (places[index] !== undefined) host.paramWrite(node.handle, index, places[index]);
    if (panning !== undefined) setPanning(node, panning);
  }

  // Makes a biquad filter's object: a lowpass whose frequency is up to half the rate.
  function openBiquad(object, context) {
    var node = openNode(object, context, 'BiquadFilterNode', 'biquad', BIQUAD, 1, 1, 0);
    addParam(node).most = host.single(context.rate / 2);
    addParam(node);
    addParam(node);
    addParam(node);
    node.filter = 'lowpass';
    return node;
  }

  // Gives a biquad filter a type.
  function setFilter(node, type) {
    host.biquadType(node.handle, FILTERS[type]);
    node.filter = type;
  }

  // new BiquadFilterNode(context, options), whose own members are read in the order of their names (Q first).
  function newBiquad(object, given, context, options) {
    var told = "Failed to construct 'BiquadFilterNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var quality = floatMember(options, 'Q', told);
    var detune = floatMember(options, 'detune', told);
    var frequency = floatMember(options, 'frequency', told);
    var gain = floatMember(options, 'gain', told);
    var member = memberOf(options, 'type');
    var type, node;
    type = member === undefined ? undefined : enumOf(member, FILTERS, 'BiquadFilterType', told);
    checkNodeOptions(null, 2, 'max', 'speakers', settings, told);
    node = openBiquad(object, record);
    applyOptions(node, settings, told);
    if (frequency !== undefined) host.paramWrite(node.handle, 0, frequency);
    if (detune !== undefined) host.paramWrite(node.handle, 1, detune);
    if (quality !== undefined) host.paramWrite(node.handle, 2, quality);
    if (gain !== undefined) host.paramWrite(node.handle, 3, gain);
    if (type !== undefined) setFilter(node, type);
  }

  // getFrequencyResponse(frequencyHz, magResponse, phaseResponse) of a filter of one type, with the native that
  // computes it, of three Float32Arrays of one length.
  function frequencyResponse(receiver, given, type, name, respond, frequency, magnitude, phase) {
    var told = `Failed to execute 'getFrequencyResponse' on '${name}': `;
    var node = needType(receiver, type);
    var count;
    needArguments(given, 3, told);
    count = host.floatsLength(frequency);
    if (count < 0) throw new TypeError(`${told}parameter 1 is not of type 'Float32Array'.`);
    if (host.floatsLength(magnitude) < 0) throw new TypeError(`${told}parameter 2 is not of type 'Float32Array'.`);
    if (host.floatsLength(phase) < 0) throw new TypeError(`${told}parameter 3 is not of type 'Float32Array'.`);
    if (host.floatsLength(magnitude) !== count || host.floatsLength(phase) !== count)
      throw host.domException('InvalidAccessError', `${told}The three arrays are not of one length.`);
    respond(node.handle, frequency, magnitude, phase);
  }

  // Makes a wave shaper's object, with no curve.
  function openShaper(object, context) {
    var node = openNode(object, context, 'WaveShaperNode', 'shaper', SHAPER, 1, 1, 0);
    node.curve = null;
    node.oversample = 'none';
    return node;
  }

  // Gives a wave shaper a curve of floats (a Float32Array or a list of the group's own), or null to take it away.  The
  // node keeps a copy, which curve gives.
  function setCurve(node, curve, told) {
    var made = host.shaperCurve(node.handle, curve);
    if (made === 1) throw host.domException('InvalidStateError', `${told}The curve needs at least 2 points.`);
    node.curve = made;
  }

  // Gives a wave shaper an oversampling.
  function setOversample(node, oversample) {
    host.shaperOversample(node.handle, OVERSAMPLES[oversample]);
    node.oversample = oversample;
  }

  // new WaveShaperNode(context, options).
  function newShaper(object, given, context, options) {
    var told = "Failed to construct 'WaveShaperNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var member = memberOf(options, 'curve');
    var curve, oversample, node;
    if (member !== undefined) curve = floatList(member, told);
    member = memberOf(options, 'oversample');
    if (member !== undefined) oversample = enumOf(member, OVERSAMPLES, 'OverSampleType', told);
    if (curve !== undefined && curve.length < 2)
      throw host.domException('InvalidStateError', `${told}The curve needs at least 2 points.`);
    checkNodeOptions(null, 2, 'max', 'speakers', settings, told);
    node = openShaper(object, record);
    applyOptions(node, settings, told);
    if (curve !== undefined) setCurve(node, curve, told);
    if (oversample !== undefined) setOversample(node, oversample);
  }

  // Makes an analyser's object, with the settings of a new one.
  function openAnalyser(object, context) {
    var node = openNode(object, context, 'AnalyserNode', 'analyser', ANALYSER, 1, 1, 0);
    node.fftSize = 2048;
    node.least = -100;
    node.most = -30;
    node.smoothing = 0.8;
    return node;
  }

  // Throws unless an analyser may measure so.
  function checkAnalysis(size, least, most, smoothing, told) {
    if (size < 32 || size > 32768 || (size & (size - 1)) !== 0)
      throw host.domException('IndexSizeError', `${told}The FFT size provided (${size}) is not a power of two in [32, 32768].`);
    if (!(least < most))
      throw host.domException('IndexSizeError', `${told}The minimum of decibels (${least}) is not less than the maximum (${most}).`);
    if (!(smoothing >= 0 && smoothing <= 1))
      throw host.domException('IndexSizeError', `${told}The smoothing time constant provided (${smoothing}) is outside the range [0, 1].`);
  }

  // Gives an analyser how to measure.
  function setAnalysis(node, size, least, most, smoothing, told) {
    checkAnalysis(size, least, most, smoothing, told);
    host.analyserSet(node.handle, size, least, most, smoothing);
    node.fftSize = size;
    node.least = least;
    node.most = most;
    node.smoothing = smoothing;
  }

  // new AnalyserNode(context, options), whose own members are read in the order of their names, and checked together.
  function newAnalyser(object, given, context, options) {
    var told = "Failed to construct 'AnalyserNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var member = memberOf(options, 'fftSize');
    var size = member === undefined ? 2048 : member >>> 0;
    var most = doubleMember(options, 'maxDecibels', told);
    var least = doubleMember(options, 'minDecibels', told);
    var smoothing = doubleMember(options, 'smoothingTimeConstant', told);
    var node;
    if (most === undefined) most = -30;
    if (least === undefined) least = -100;
    if (smoothing === undefined) smoothing = 0.8;
    checkAnalysis(size, least, most, smoothing, told);
    checkNodeOptions(null, 2, 'max', 'speakers', settings, told);
    node = openAnalyser(object, record);
    applyOptions(node, settings, told);
    setAnalysis(node, size, least, most, smoothing, told);
  }

  // The four readings of an analyser: the spectrum or the latest sound, as floats or as bytes.
  function analyse(receiver, given, method, array, spectrum, bytes) {
    var told = `Failed to execute '${method}' on 'AnalyserNode': `;
    var node = needType(receiver, 'analyser');
    needArguments(given, 1, told);
    if (!bytes && host.floatsLength(array) < 0) throw new TypeError(`${told}parameter 1 is not of type 'Float32Array'.`);
    host.analyserRead(node.handle, array, spectrum, bytes);
  }

  // Makes a convolver's object, with no response and the normalization on.
  function openConvolver(object, context) {
    var node = openNode(object, context, 'ConvolverNode', 'convolver', CONVOLVER, 1, 1, 0);
    node.mode = 'clamped-max';
    node.limits = PANNER_LIMITS;
    node.buffer = null;
    node.normalize = true;
    return node;
  }

  // Throws unless a buffer's record may be a response of a convolver of the context: 1, 2 or 4 channels, at the rate.
  function checkResponse(buffer, context, told) {
    if (buffer === null) return;
    if (buffer.channels !== 1 && buffer.channels !== 2 && buffer.channels !== 4)
      throw host.domException('NotSupportedError', `${told}The buffer must have 1, 2 or 4 channels, not ${buffer.channels}.`);
    if (buffer.rate !== context.rate)
      throw host.domException('NotSupportedError', `${told}The buffer's sample rate (${buffer.rate}) is not the context's (${context.rate}).`);
  }

  // Whether the page transferred the bytes of a channel of a buffer away.
  function transferredAway(buffer) {
    var channel, held;
    for (channel = 0; channel < buffer.channels; channel++) {
      held = buffer.data[channel];
      if (held !== undefined && host.floatsLength(held) === 0) return true;
    }
    return false;
  }

  // Gives a convolver its response, which the engine copies with the node's normalization as it is now, or takes it
  // away for null.  A buffer whose bytes were transferred away gives no sound.
  function setResponse(node, value, told) {
    var buffer = bufferOf(value, told);
    var handle = null;
    checkResponse(buffer, node.context, told);
    if (buffer !== null && !transferredAway(buffer)) handle = buffer.handle;
    if (host.convolverBuffer(node.handle, handle, node.normalize) !== 0)
      throw host.domException('NotSupportedError', `${told}The buffer cannot be a response.`);
    node.buffer = buffer === null ? null : value;
  }

  // new ConvolverNode(context, options), whose own members are read after AudioNodeOptions' in the order of their names.
  function newConvolver(object, given, context, options) {
    var told = "Failed to construct 'ConvolverNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var value = memberOf(options, 'buffer');
    var buffer = null;
    var disable, node;
    if (value !== undefined) buffer = bufferOf(value, `${told}Failed to read the 'buffer' property: `);
    disable = !!memberOf(options, 'disableNormalization');
    checkNodeOptions(PANNER_LIMITS, 2, 'clamped-max', 'speakers', settings, told);
    checkResponse(buffer, record, told);
    node = openConvolver(object, record);
    applyOptions(node, settings, told);
    node.normalize = !disable;
    if (value !== undefined) setResponse(node, value, told);
  }

  // Makes a dynamics compressor's object, whose threshold, knee, ratio, attack and release are one value a quantum.
  function openCompressor(object, context) {
    var node = openNode(object, context, 'DynamicsCompressorNode', 'compressor', COMPRESSOR, 1, 1, 0);
    var index;
    node.mode = 'clamped-max';
    node.limits = PANNER_LIMITS;
    for (index = 0; index < 5; index++) addParam(node).fixedRate = true;
    return node;
  }

  // new DynamicsCompressorNode(context, options), whose own members are read in the order of their names.
  function newCompressor(object, given, context, options) {
    var told = "Failed to construct 'DynamicsCompressorNode': ";
    var record = constructorArguments(given, context, options, told);
    var settings = nodeOptions(options, told);
    var attack = floatMember(options, 'attack', told);
    var knee = floatMember(options, 'knee', told);
    var ratio = floatMember(options, 'ratio', told);
    var release = floatMember(options, 'release', told);
    var threshold = floatMember(options, 'threshold', told);
    var node;
    checkNodeOptions(PANNER_LIMITS, 2, 'clamped-max', 'speakers', settings, told);
    node = openCompressor(object, record);
    applyOptions(node, settings, told);
    if (threshold !== undefined) host.paramWrite(node.handle, 0, threshold);
    if (knee !== undefined) host.paramWrite(node.handle, 1, knee);
    if (ratio !== undefined) host.paramWrite(node.handle, 2, ratio);
    if (attack !== undefined) host.paramWrite(node.handle, 3, attack);
    if (release !== undefined) host.paramWrite(node.handle, 4, release);
  }

  // Throws unless the lists can be an IIR filter's coefficients: 1 to 20 of each, some feedforward and the first
  // feedback not 0.
  function checkCoefficients(forward, back, told) {
    var index;
    if (forward.length < 1 || forward.length > 20)
      throw host.domException('NotSupportedError', `${told}The number of feedforward coefficients (${forward.length}) is outside the range [1, 20].`);
    if (back.length < 1 || back.length > 20)
      throw host.domException('NotSupportedError', `${told}The number of feedback coefficients (${back.length}) is outside the range [1, 20].`);
    for (index = 0; index < forward.length && forward[index] === 0; index++);
    if (index === forward.length) throw host.domException('InvalidStateError', `${told}All the feedforward coefficients are zero.`);
    if (back[0] === 0) throw host.domException('InvalidStateError', `${told}The first feedback coefficient is zero.`);
  }

  // Makes an IIR filter's object with checked lists of coefficients.
  function openFilter(object, context, forward, back) {
    var handle = host.iirMake(context.handle, forward, back);
    return keepNode(object, 'IIRFilterNode', context, handle, 'iir', 1, 1);
  }

  // A member of IIRFilterOptions, which is required: a sequence of doubles.
  function coefficientsMember(options, name, told) {
    var member = memberOf(options, name);
    if (member === undefined)
      throw new TypeError(`${told}Failed to read the '${name}' property from 'IIRFilterOptions': Required member is undefined.`);
    return doubleList(member, told);
  }

  // new IIRFilterNode(context, options), whose own members are read after AudioNodeOptions' in the order of their names.
  function newFilter(object, given, context, options) {
    var told = "Failed to construct 'IIRFilterNode': ";
    var record, settings, back, forward;
    if (given < 2) throw new TypeError(`${told}2 arguments required, but only ${given} present.`);
    record = constructorArguments(given, context, options, told);
    settings = nodeOptions(options, told);
    back = coefficientsMember(options, 'feedback', told);
    forward = coefficientsMember(options, 'feedforward', told);
    checkCoefficients(forward, back, told);
    checkNodeOptions(null, 2, 'max', 'speakers', settings, told);
    applyOptions(openFilter(object, record, forward, back), settings, told);
  }

  // context.createIIRFilter(feedforward, feedback).
  function createFilter(receiver, given, feedforward, feedback) {
    var told = "Failed to execute 'createIIRFilter' on 'BaseAudioContext': ";
    var context = need(receiver, 'context');
    var forward, back, object;
    needArguments(given, 2, told);
    forward = doubleList(feedforward, told);
    back = doubleList(feedback, told);
    checkCoefficients(forward, back, told);
    object = create(host.prototype('IIRFilterNode'));
    openFilter(object, context, forward, back);
    return object;
  }

  return {
    // The engine's news of the context of a number, told on the page's thread; a task acts on them.
    __news: function (number, bits) {
      var context = busy[number];
      if (context !== undefined) support.post(function () { deliver(context, bits); });
    },
    // The engine's news that the decoding of a number is done, told on the page's thread; a task takes what it came to.
    __decoded: function (number) {
      if (decodings[number] !== undefined) support.post(function () { decoded(number); });
    },
    AudioParam: {
      get_value: function (receiver) {
        var param = need(receiver, 'param');
        var value = host.paramRead(param.node.handle, param.index);
        if (param.least !== undefined && value < param.least) return param.least;
        if (param.most !== undefined && value > param.most) return param.most;
        return value;
      },
      set_value: function (receiver, value) {
        var told = "Failed to set the 'value' property on 'AudioParam': ";
        var param = need(receiver, 'param');
        var number = floatOf(value, told);
        answered(host.paramWrite(param.node.handle, param.index, number), told);
      },
      get_automationRate: function (receiver) { return need(receiver, 'param').rate; },
      set_automationRate: function (receiver, value) {
        var param = need(receiver, 'param');
        var text = `${value}`;
        if (text !== 'a-rate' && text !== 'k-rate') return;
        if (param.fixedRate && text !== param.rate)
          throw host.domException('InvalidStateError',
            "Failed to set the 'automationRate' property on 'AudioParam': The rate of this AudioParam cannot be changed.");
        param.rate = text;
        if (param.node.panningModel !== 'HRTF') giveRate(param);
      },
      get_defaultValue: function (receiver) { return info(receiver, 0); },
      get_minValue: function (receiver) { return info(receiver, 1); },
      get_maxValue: function (receiver) { return info(receiver, 2); },
      setValueAtTime: function (receiver, value, time) {
        return valueAtTime(receiver, arguments.length - 1, 'setValueAtTime', SET, value, time);
      },
      linearRampToValueAtTime: function (receiver, value, time) {
        return valueAtTime(receiver, arguments.length - 1, 'linearRampToValueAtTime', LINEAR, value, time);
      },
      exponentialRampToValueAtTime: function (receiver, value, time) {
        return valueAtTime(receiver, arguments.length - 1, 'exponentialRampToValueAtTime', EXPONENTIAL, value, time);
      },
      setTargetAtTime: function (receiver, value, time, constant) {
        return targetAtTime(receiver, arguments.length - 1, value, time, constant);
      },
      setValueCurveAtTime: function (receiver, values, time, duration) {
        return curveAtTime(receiver, arguments.length - 1, values, time, duration);
      },
      cancelScheduledValues: function (receiver, time) {
        return cancel(receiver, arguments.length - 1, 'cancelScheduledValues', CANCEL, time);
      },
      cancelAndHoldAtTime: function (receiver, time) {
        return cancel(receiver, arguments.length - 1, 'cancelAndHoldAtTime', HOLD, time);
      }
    },
    Worklet: {
      addModule: function (receiver, moduleURL, options) { return addModule(receiver, arguments.length - 1, moduleURL, options); }
    },
    AudioWorklet: {
      get_port: function (receiver) { return need(receiver, 'worklet').context.worklet.port; }
    },
    BaseAudioContext: {
      get_destination: function (receiver) { return need(receiver, 'context').destination; },
      get_listener: function (receiver) { return listenerOf(need(receiver, 'context')); },
      get_sampleRate: function (receiver) { return need(receiver, 'context').rate; },
      get_audioWorklet: function (receiver) { return worklet(receiver); },
      get_currentTime: function (receiver) { return timeNow(need(receiver, 'context')); },
      get_state: function (receiver) {
        var context = need(receiver, 'context');
        if (!context.offline && !context.attached()) return 'closed';
        return context.state;
      },
      get_onstatechange: function (receiver) {
        need(receiver, 'context');
        return call(support.handlers.statechange.get, receiver);
      },
      set_onstatechange: function (receiver, value) {
        need(receiver, 'context');
        call(support.handlers.statechange.set, receiver, value);
      },
      createBuffer: function (receiver, channels, length, rate) {
        return createBuffer(receiver, arguments.length - 1, channels, length, rate);
      },
      createBufferSource: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('AudioBufferSourceNode'));
        openBufferSource(object, context);
        return object;
      },
      createOscillator: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('OscillatorNode'));
        openOscillator(object, context);
        return object;
      },
      createPeriodicWave: function (receiver, real, imaginary, constraints) {
        return createPeriodicWave(receiver, arguments.length - 1, real, imaginary, constraints);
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
      createScriptProcessor: function (receiver, size, inputs, outputs) {
        return createScriptProcessor(receiver, size, inputs, outputs);
      },
      createDelay: function (receiver, longest) {
        var told = "Failed to execute 'createDelay' on 'BaseAudioContext': ";
        var context = need(receiver, 'context');
        var seconds = longest === undefined ? 1 : timeOf(longest, told);
        var object;
        checkLongest(seconds, told);
        object = create(host.prototype('DelayNode'));
        openDelay(object, context, seconds);
        return object;
      },
      createChannelSplitter: function (receiver, outputs) {
        var context = need(receiver, 'context');
        var count = outputs === undefined ? 6 : outputs >>> 0;
        var object;
        checkPorts(count, "Failed to execute 'createChannelSplitter' on 'BaseAudioContext': ");
        object = create(host.prototype('ChannelSplitterNode'));
        openSplitter(object, context, count);
        return object;
      },
      createChannelMerger: function (receiver, inputs) {
        var context = need(receiver, 'context');
        var count = inputs === undefined ? 6 : inputs >>> 0;
        var object;
        checkPorts(count, "Failed to execute 'createChannelMerger' on 'BaseAudioContext': ");
        object = create(host.prototype('ChannelMergerNode'));
        openMerger(object, context, count);
        return object;
      },
      createPanner: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('PannerNode'));
        openPanner(object, context);
        return object;
      },
      createStereoPanner: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('StereoPannerNode'));
        openStereoPanner(object, context);
        return object;
      },
      createBiquadFilter: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('BiquadFilterNode'));
        openBiquad(object, context);
        return object;
      },
      createWaveShaper: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('WaveShaperNode'));
        openShaper(object, context);
        return object;
      },
      createAnalyser: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('AnalyserNode'));
        openAnalyser(object, context);
        return object;
      },
      createConvolver: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('ConvolverNode'));
        openConvolver(object, context);
        return object;
      },
      createDynamicsCompressor: function (receiver) {
        var context = need(receiver, 'context');
        var object = create(host.prototype('DynamicsCompressorNode'));
        openCompressor(object, context);
        return object;
      },
      createIIRFilter: function (receiver, feedforward, feedback) {
        return createFilter(receiver, arguments.length - 1, feedforward, feedback);
      },
      get_renderQuantumSize: function (receiver) {
        need(receiver, 'context');
        return 128;
      },
      decodeAudioData: function (receiver, data, success, failure) {
        return decodeAudioData(receiver, arguments.length - 1, data, success, failure);
      }
    },
    AudioContext: {
      construct: function (object, options) { newAudio(object, options); },
      get_baseLatency: function (receiver) { return 128 / needOnline(receiver).rate; },
      get_outputLatency: function (receiver) { return host.livePosition(needOnline(receiver).handle, 1); },
      get_onerror: function (receiver) {
        needOnline(receiver);
        return call(support.handlers.error.get, receiver);
      },
      set_onerror: function (receiver, value) {
        needOnline(receiver);
        call(support.handlers.error.set, receiver, value);
      },
      close: function (receiver) { return closeAudio(receiver); },
      createMediaElementSource: function (receiver, element) {
        return createMediaSource(receiver, arguments.length - 1, element);
      },
      getOutputTimestamp: function (receiver) { return timestamp(receiver); },
      resume: function (receiver) { return resumeAudio(receiver); },
      suspend: function (receiver) { return suspendAudio(receiver); }
    },
    OfflineAudioContext: {
      construct: function (object, first, second, third) {
        newOffline(object, arguments.length - 1, first, second, third);
      },
      get_length: function (receiver) { return needOffline(receiver).length; },
      startRendering: function (receiver) { return startRendering(receiver); },
      suspend: function (receiver, time) { return suspend(receiver, arguments.length - 1, time); },
      resume: function (receiver) { return resume(receiver); },
      get_oncomplete: function (receiver) {
        needOffline(receiver);
        return call(support.handlers.complete.get, receiver);
      },
      set_oncomplete: function (receiver, value) {
        needOffline(receiver);
        call(support.handlers.complete.set, receiver, value);
      }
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
    AudioListener: {
      get_positionX: function (receiver) { return need(receiver, 'listener').params[0].object; },
      get_positionY: function (receiver) { return need(receiver, 'listener').params[1].object; },
      get_positionZ: function (receiver) { return need(receiver, 'listener').params[2].object; },
      get_forwardX: function (receiver) { return need(receiver, 'listener').params[3].object; },
      get_forwardY: function (receiver) { return need(receiver, 'listener').params[4].object; },
      get_forwardZ: function (receiver) { return need(receiver, 'listener').params[5].object; },
      get_upX: function (receiver) { return need(receiver, 'listener').params[6].object; },
      get_upY: function (receiver) { return need(receiver, 'listener').params[7].object; },
      get_upZ: function (receiver) { return need(receiver, 'listener').params[8].object; },
      setPosition: function (receiver, x, y, z) {
        setVector(need(receiver, 'listener'), 0, arguments.length - 1, [x, y, z],
          "Failed to execute 'setPosition' on 'AudioListener': ");
      },
      setOrientation: function (receiver, x, y, z, xUp, yUp, zUp) {
        setVector(need(receiver, 'listener'), 3, arguments.length - 1, [x, y, z, xUp, yUp, zUp],
          "Failed to execute 'setOrientation' on 'AudioListener': ");
      }
    },
    AudioDestinationNode: {
      get_maxChannelCount: function (receiver) { return needDestination(receiver).context.channels; }
    },
    AudioWorkletNode: {
      construct: function (object, context, name, options) {
        newWorklet(object, arguments.length - 1, context, name, options);
      },
      get_port: function (receiver) { return needType(receiver, 'worklet').port; },
      get_parameters: function (receiver) { return parameterMap(receiver); },
      get_onprocessorerror: function (receiver) {
        needType(receiver, 'worklet');
        return call(support.handlers.processorerror.get, receiver);
      },
      set_onprocessorerror: function (receiver, value) {
        needType(receiver, 'worklet');
        call(support.handlers.processorerror.set, receiver, value);
      }
    },
    AudioParamMap: {
      get_size: function (receiver) { return need(receiver, 'paramMap').node.names.length; },
      get: function (receiver, key) {
        var place = mapKey(receiver, arguments.length - 1, key, 'get');
        if (place < 0) return undefined;
        return need(receiver, 'paramMap').node.params[place].object;
      },
      has: function (receiver, key) { return mapKey(receiver, arguments.length - 1, key, 'has') >= 0; },
      entries: function (receiver) { return mapIterator(receiver, 'entries'); },
      keys: function (receiver) { return mapIterator(receiver, 'keys'); },
      values: function (receiver) { return mapIterator(receiver, 'values'); },
      forEach: function (receiver, callback, thisArg) { mapForEach(receiver, arguments.length - 1, callback, thisArg); }
    },
    MediaElementAudioSourceNode: {
      construct: function (object, context, options) { newMedia(object, arguments.length - 1, context, options); },
      get_mediaElement: function (receiver) { return needType(receiver, 'media').element; }
    },
    ScriptProcessorNode: {
      get_bufferSize: function (receiver) { return needType(receiver, 'script').size; },
      get_onaudioprocess: function (receiver) {
        needType(receiver, 'script');
        return call(support.handlers.audioprocess.get, receiver);
      },
      set_onaudioprocess: function (receiver, value) {
        needType(receiver, 'script');
        call(support.handlers.audioprocess.set, receiver, value);
      }
    },
    GainNode: {
      construct: function (object, context, options) { newGain(object, arguments.length - 1, context, options); },
      get_gain: function (receiver) {
        var node = need(receiver, 'node');
        if (node.type !== 'gain') throw new TypeError('Illegal invocation');
        return node.params[0].object;
      }
    },
    ConstantSourceNode: {
      construct: function (object, context, options) { newConstant(object, arguments.length - 1, context, options); },
      get_offset: function (receiver) {
        var node = need(receiver, 'node');
        if (node.type !== 'constant') throw new TypeError('Illegal invocation');
        return node.params[0].object;
      }
    },
    AudioScheduledSourceNode: {
      get_onended: function (receiver) {
        needSource(receiver);
        return call(support.handlers.ended.get, receiver);
      },
      set_onended: function (receiver, value) {
        needSource(receiver);
        call(support.handlers.ended.set, receiver, value);
      },
      start: function (receiver, when) {
        var told = "Failed to execute 'start' on 'AudioScheduledSourceNode': ";
        startSource(needSource(receiver), when, undefined, undefined, told);
      },
      stop: function (receiver, when) { stopSource(receiver, when); }
    },
    AudioBufferSourceNode: {
      construct: function (object, context, options) { newBufferSource(object, arguments.length - 1, context, options); },
      get_buffer: function (receiver) { return needType(receiver, 'buffer').buffer; },
      set_buffer: function (receiver, value) {
        setBuffer(needType(receiver, 'buffer'), value, "Failed to set the 'buffer' property on 'AudioBufferSourceNode': ");
      },
      get_playbackRate: function (receiver) { return needType(receiver, 'buffer').params[0].object; },
      get_detune: function (receiver) { return needType(receiver, 'buffer').params[1].object; },
      get_loop: function (receiver) { return needType(receiver, 'buffer').loop; },
      set_loop: function (receiver, value) {
        var node = needType(receiver, 'buffer');
        node.loop = !!value;
        setLoop(node);
      },
      get_loopStart: function (receiver) { return needType(receiver, 'buffer').loopStart; },
      set_loopStart: function (receiver, value) {
        var node = needType(receiver, 'buffer');
        node.loopStart = timeOf(value, "Failed to set the 'loopStart' property on 'AudioBufferSourceNode': ");
        setLoop(node);
      },
      get_loopEnd: function (receiver) { return needType(receiver, 'buffer').loopEnd; },
      set_loopEnd: function (receiver, value) {
        var node = needType(receiver, 'buffer');
        node.loopEnd = timeOf(value, "Failed to set the 'loopEnd' property on 'AudioBufferSourceNode': ");
        setLoop(node);
      },
      start: function (receiver, when, offset, duration) {
        var told = "Failed to execute 'start' on 'AudioBufferSourceNode': ";
        startSource(needType(receiver, 'buffer'), when, offset, duration, told);
      }
    },
    OscillatorNode: {
      construct: function (object, context, options) { newOscillator(object, arguments.length - 1, context, options); },
      get_type: function (receiver) { return needType(receiver, 'oscillator').shape; },
      set_type: function (receiver, value) {
        var node = needType(receiver, 'oscillator');
        var text = `${value}`;
        if (TYPES[text] === undefined) return;
        if (text === 'custom')
          throw host.domException('InvalidStateError',
            "Failed to set the 'type' property on 'OscillatorNode': The type 'custom' is set with setPeriodicWave.");
        setShape(node, text);
      },
      get_frequency: function (receiver) { return needType(receiver, 'oscillator').params[0].object; },
      get_detune: function (receiver) { return needType(receiver, 'oscillator').params[1].object; },
      setPeriodicWave: function (receiver, value) {
        var told = "Failed to execute 'setPeriodicWave' on 'OscillatorNode': ";
        var node = needType(receiver, 'oscillator');
        var wave;
        needArguments(arguments.length - 1, 1, told);
        wave = waveOf(value, told);
        checkWaveContext(wave, node.context, told);
        setWave(node, wave);
      }
    },
    AudioBuffer: {
      construct: function (object, options) { newBuffer(object, arguments.length - 1, options); },
      get_length: function (receiver) { return need(receiver, 'buffer').length; },
      get_duration: function (receiver) {
        var buffer = need(receiver, 'buffer');
        return buffer.length / buffer.rate;
      },
      get_sampleRate: function (receiver) { return need(receiver, 'buffer').rate; },
      get_numberOfChannels: function (receiver) { return need(receiver, 'buffer').channels; },
      getChannelData: function (receiver, channel) { return getChannelData(receiver, arguments.length - 1, channel); },
      copyFromChannel: function (receiver, destination, channel, start) {
        copyChannel(receiver, arguments.length - 1, 'copyFromChannel', destination, channel, start, false);
      },
      copyToChannel: function (receiver, source, channel, start) {
        copyChannel(receiver, arguments.length - 1, 'copyToChannel', source, channel, start, true);
      }
    },
    PeriodicWave: {
      construct: function (object, context, options) { newWave(object, arguments.length - 1, context, options); }
    },
    DelayNode: {
      construct: function (object, context, options) { newDelay(object, arguments.length - 1, context, options); },
      get_delayTime: function (receiver) { return needType(receiver, 'delay').params[0].object; }
    },
    ChannelSplitterNode: {
      construct: function (object, context, options) { newSplitter(object, arguments.length - 1, context, options); }
    },
    ChannelMergerNode: {
      construct: function (object, context, options) { newMerger(object, arguments.length - 1, context, options); }
    },
    StereoPannerNode: {
      construct: function (object, context, options) { newStereoPanner(object, arguments.length - 1, context, options); },
      get_pan: function (receiver) { return needType(receiver, 'stereoPanner').params[0].object; }
    },
    PannerNode: {
      construct: function (object, context, options) { newPanner(object, arguments.length - 1, context, options); },
      get_panningModel: function (receiver) { return needType(receiver, 'panner').panningModel; },
      set_panningModel: function (receiver, value) {
        var node = needType(receiver, 'panner');
        var text = `${value}`;
        if (PANNINGS[text] !== undefined) setPanning(node, text);
      },
      get_positionX: function (receiver) { return needType(receiver, 'panner').params[0].object; },
      get_positionY: function (receiver) { return needType(receiver, 'panner').params[1].object; },
      get_positionZ: function (receiver) { return needType(receiver, 'panner').params[2].object; },
      get_orientationX: function (receiver) { return needType(receiver, 'panner').params[3].object; },
      get_orientationY: function (receiver) { return needType(receiver, 'panner').params[4].object; },
      get_orientationZ: function (receiver) { return needType(receiver, 'panner').params[5].object; },
      get_distanceModel: function (receiver) { return needType(receiver, 'panner').distanceModel; },
      set_distanceModel: function (receiver, value) {
        var told = "Failed to set the 'distanceModel' property on 'PannerNode': ";
        var node = needType(receiver, 'panner');
        var text = `${value}`;
        if (DISTANCES[text] !== undefined) changePanner(node, 'distanceModel', text, told);
      },
      get_refDistance: function (receiver) { return needType(receiver, 'panner').refDistance; },
      set_refDistance: function (receiver, value) {
        var told = "Failed to set the 'refDistance' property on 'PannerNode': ";
        var node = needType(receiver, 'panner');
        changePanner(node, 'refDistance', timeOf(value, told), told);
      },
      get_maxDistance: function (receiver) { return needType(receiver, 'panner').maxDistance; },
      set_maxDistance: function (receiver, value) {
        var told = "Failed to set the 'maxDistance' property on 'PannerNode': ";
        var node = needType(receiver, 'panner');
        changePanner(node, 'maxDistance', timeOf(value, told), told);
      },
      get_rolloffFactor: function (receiver) { return needType(receiver, 'panner').rolloffFactor; },
      set_rolloffFactor: function (receiver, value) {
        var told = "Failed to set the 'rolloffFactor' property on 'PannerNode': ";
        var node = needType(receiver, 'panner');
        changePanner(node, 'rolloffFactor', timeOf(value, told), told);
      },
      get_coneInnerAngle: function (receiver) { return needType(receiver, 'panner').coneInnerAngle; },
      set_coneInnerAngle: function (receiver, value) {
        var told = "Failed to set the 'coneInnerAngle' property on 'PannerNode': ";
        var node = needType(receiver, 'panner');
        changePanner(node, 'coneInnerAngle', timeOf(value, told), told);
      },
      get_coneOuterAngle: function (receiver) { return needType(receiver, 'panner').coneOuterAngle; },
      set_coneOuterAngle: function (receiver, value) {
        var told = "Failed to set the 'coneOuterAngle' property on 'PannerNode': ";
        var node = needType(receiver, 'panner');
        changePanner(node, 'coneOuterAngle', timeOf(value, told), told);
      },
      get_coneOuterGain: function (receiver) { return needType(receiver, 'panner').coneOuterGain; },
      set_coneOuterGain: function (receiver, value) {
        var told = "Failed to set the 'coneOuterGain' property on 'PannerNode': ";
        var node = needType(receiver, 'panner');
        changePanner(node, 'coneOuterGain', timeOf(value, told), told);
      },
      setPosition: function (receiver, x, y, z) {
        setVector(needType(receiver, 'panner'), 0, arguments.length - 1, [x, y, z],
          "Failed to execute 'setPosition' on 'PannerNode': ");
      },
      setOrientation: function (receiver, x, y, z) {
        setVector(needType(receiver, 'panner'), 3, arguments.length - 1, [x, y, z],
          "Failed to execute 'setOrientation' on 'PannerNode': ");
      }
    },
    BiquadFilterNode: {
      construct: function (object, context, options) { newBiquad(object, arguments.length - 1, context, options); },
      get_type: function (receiver) { return needType(receiver, 'biquad').filter; },
      set_type: function (receiver, value) {
        var node = needType(receiver, 'biquad');
        var text = `${value}`;
        if (FILTERS[text] !== undefined) setFilter(node, text);
      },
      get_frequency: function (receiver) { return needType(receiver, 'biquad').params[0].object; },
      get_detune: function (receiver) { return needType(receiver, 'biquad').params[1].object; },
      get_Q: function (receiver) { return needType(receiver, 'biquad').params[2].object; },
      get_gain: function (receiver) { return needType(receiver, 'biquad').params[3].object; },
      getFrequencyResponse: function (receiver, frequency, magnitude, phase) {
        frequencyResponse(receiver, arguments.length - 1, 'biquad', 'BiquadFilterNode', host.biquadResponse,
          frequency, magnitude, phase);
      }
    },
    WaveShaperNode: {
      construct: function (object, context, options) { newShaper(object, arguments.length - 1, context, options); },
      get_curve: function (receiver) { return needType(receiver, 'shaper').curve; },
      set_curve: function (receiver, value) {
        var told = "Failed to set the 'curve' property on 'WaveShaperNode': ";
        var node = needType(receiver, 'shaper');
        var curve = value === undefined ? null : value;
        if (curve !== null && host.floatsLength(curve) < 0)
          throw new TypeError(`${told}The provided value is not of type 'Float32Array'.`);
        setCurve(node, curve, told);
      },
      get_oversample: function (receiver) { return needType(receiver, 'shaper').oversample; },
      set_oversample: function (receiver, value) {
        var node = needType(receiver, 'shaper');
        var text = `${value}`;
        if (OVERSAMPLES[text] !== undefined) setOversample(node, text);
      }
    },
    ConvolverNode: {
      construct: function (object, context, options) { newConvolver(object, arguments.length - 1, context, options); },
      get_buffer: function (receiver) { return needType(receiver, 'convolver').buffer; },
      set_buffer: function (receiver, value) {
        setResponse(needType(receiver, 'convolver'), value, "Failed to set the 'buffer' property on 'ConvolverNode': ");
      },
      get_normalize: function (receiver) { return needType(receiver, 'convolver').normalize; },
      set_normalize: function (receiver, value) { needType(receiver, 'convolver').normalize = !!value; }
    },
    DynamicsCompressorNode: {
      construct: function (object, context, options) { newCompressor(object, arguments.length - 1, context, options); },
      get_threshold: function (receiver) { return needType(receiver, 'compressor').params[0].object; },
      get_knee: function (receiver) { return needType(receiver, 'compressor').params[1].object; },
      get_ratio: function (receiver) { return needType(receiver, 'compressor').params[2].object; },
      get_reduction: function (receiver) { return host.compressorReduction(needType(receiver, 'compressor').handle); },
      get_attack: function (receiver) { return needType(receiver, 'compressor').params[3].object; },
      get_release: function (receiver) { return needType(receiver, 'compressor').params[4].object; }
    },
    IIRFilterNode: {
      construct: function (object, context, options) { newFilter(object, arguments.length - 1, context, options); },
      getFrequencyResponse: function (receiver, frequency, magnitude, phase) {
        frequencyResponse(receiver, arguments.length - 1, 'iir', 'IIRFilterNode', host.iirResponse,
          frequency, magnitude, phase);
      }
    },
    AnalyserNode: {
      construct: function (object, context, options) { newAnalyser(object, arguments.length - 1, context, options); },
      get_fftSize: function (receiver) { return needType(receiver, 'analyser').fftSize; },
      set_fftSize: function (receiver, value) {
        var told = "Failed to set the 'fftSize' property on 'AnalyserNode': ";
        var node = needType(receiver, 'analyser');
        setAnalysis(node, value >>> 0, node.least, node.most, node.smoothing, told);
      },
      get_frequencyBinCount: function (receiver) { return needType(receiver, 'analyser').fftSize / 2; },
      get_minDecibels: function (receiver) { return needType(receiver, 'analyser').least; },
      set_minDecibels: function (receiver, value) {
        var told = "Failed to set the 'minDecibels' property on 'AnalyserNode': ";
        var node = needType(receiver, 'analyser');
        setAnalysis(node, node.fftSize, timeOf(value, told), node.most, node.smoothing, told);
      },
      get_maxDecibels: function (receiver) { return needType(receiver, 'analyser').most; },
      set_maxDecibels: function (receiver, value) {
        var told = "Failed to set the 'maxDecibels' property on 'AnalyserNode': ";
        var node = needType(receiver, 'analyser');
        setAnalysis(node, node.fftSize, node.least, timeOf(value, told), node.smoothing, told);
      },
      get_smoothingTimeConstant: function (receiver) { return needType(receiver, 'analyser').smoothing; },
      set_smoothingTimeConstant: function (receiver, value) {
        var told = "Failed to set the 'smoothingTimeConstant' property on 'AnalyserNode': ";
        var node = needType(receiver, 'analyser');
        setAnalysis(node, node.fftSize, node.least, node.most, timeOf(value, told), told);
      },
      getFloatFrequencyData: function (receiver, array) {
        analyse(receiver, arguments.length - 1, 'getFloatFrequencyData', array, true, false);
      },
      getByteFrequencyData: function (receiver, array) {
        analyse(receiver, arguments.length - 1, 'getByteFrequencyData', array, true, true);
      },
      getFloatTimeDomainData: function (receiver, array) {
        analyse(receiver, arguments.length - 1, 'getFloatTimeDomainData', array, false, false);
      },
      getByteTimeDomainData: function (receiver, array) {
        analyse(receiver, arguments.length - 1, 'getByteTimeDomainData', array, false, true);
      }
    }
  };
})
