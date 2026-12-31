// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLMediaElement, HTMLVideoElement, TimeRanges, MediaError and Audio().  The text tracks are text-track.js's.
  // The element's state is the host's (the page's media): mediaState reads it, mediaCall asks for a play, a seek, a load, a rate, the volume;
  // the host's news (events to queue, play() promises to settle) comes to one hook, which only queues work behind a timer of this window.
  var MEDIA_STATE = 0, MEDIA_PLAY = 1, MEDIA_PAUSE = 2, MEDIA_SEEK = 3, MEDIA_LOAD = 4, MEDIA_RATE = 5, MEDIA_DEFAULT_RATE = 6;
  var MEDIA_VOLUME = 7, MEDIA_MUTED = 8, MEDIA_PRESERVES_PITCH = 9, MEDIA_CUE_AT = 10, MEDIA_FRAMES = 11;
  var MEDIA_BUFFERED = 0, MEDIA_SEEKABLE = 1, MEDIA_PLAYED = 2;
  var mediaPost = function (fn) { SET_TIMEOUT(fn, 0); };
  var mediaEvent = g.Event;
  var mediaURL = g.URL;
  var mediaPending = new WeakMap();
  var mediaSrcObjects = new WeakMap();
  var mediaErrors = new WeakMap();
  var mediaTextTracks = new WeakMap();
  // While a native of a MediaSource runs, the events the host queues wait here (a list of functions), to be posted after the
  // events of the script's side of the same step.
  var mediaHeld = null;
  var mediaObjectSelect = null;
  var mediaDetach = null;
  var mediaRangesToken = {};
  var mediaErrorToken = {};
  var mediaQualityToken = {};
  var mediaCapabilitiesToken = {};
  var mediaStart = Date.now();
  var mediaSettleMessages = {
    AbortError: 'The play() request was interrupted.',
    NotSupportedError: 'The element has no supported sources.'
  };
  native.setMediaHook(function (what, element, text) {
    var list, object;
    try {
      if (what === 1) {
        // The cues are looked at first, so that their events come before what the page's listeners do at this one.
        cueMediaEvent(element, text);
        syncTracksSoon(element);
        list = function () { EVENT_TARGET_DISPATCH(element, new mediaEvent(text)); };
        if (mediaHeld !== null) mediaHeld.push(list);
        else mediaPost(list);
        return 0;
      }
      if (what === 2) {
        list = mediaPending.get(element);
        if (!list || list.length === 0) return 0;
        mediaPending.set(element, []);
        mediaPost(function () {
          var i, message = mediaSettleMessages[text] || 'The play() request failed.';
          for (i = 0; i < list.length; i++) {
            if (text === null) list[i][0]();
            else list[i][1](new DOMException(message, text));
          }
        });
        return 0;
      }
      if (what === 3) {
        object = text === null ? mediaSrcObjects.get(element) : objectUrls.get(objectUrlName(text));
        if (!object) return 0;
        return mediaObjectSelect ? mediaObjectSelect(element, object) : 2;
      }
      if (what === 4) {
        if (mediaDetach) mediaDetach(element);
        return 0;
      }
      if (what === 5) {
        marchCues(element, true);
        return 0;
      }
      if (what === 6) {
        syncTracksSoon(element);
        return 0;
      }
    } catch (e) {
    }
    return 0;
  });
  // requestVideoFrameCallback: each video's callbacks and the picture they were last called for.  A video that waits for one is held
  // until its callbacks ran or were cancelled.
  var videoFrames = new SAFE_WEAK_MAP(), videoFramesWaiting = new SAFE_SET();
  var VIDEO_REPORT = g.reportError,
      VIDEO_LOCAL_NAME = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'localName').get);
  // The video a member is called on (a TypeError for anything else).
  function videoReceiver(value) {
    var video = false;
    try { video = VIDEO_LOCAL_NAME(value) === 'video' && native.mediaState(value) !== undefined; } catch (e) { }
    if (!video) throw new TypeError('Illegal invocation');
    return value;
  }
  function videoFramesOf(element) {
    var frames = WEAK_MAP_GET(videoFrames, element);
    if (frames === undefined) {
      frames = { __proto__: null, list: nodeArray(), running: null, next: 1, presented: 0, seen: 0 };
      WEAK_MAP_SET(videoFrames, element, frames);
    }
    return frames;
  }
  // A video whose callbacks are all gone waits no more.
  function videoFramesSettle(element, frames) {
    if (frames.list.length !== 0 || !SET_HAS(videoFramesWaiting, element)) return;
    SET_DELETE(videoFramesWaiting, element);
    native.mediaCall(element, MEDIA_FRAMES, 0);
  }
  // Calls the callbacks a video waits with when the host saw a picture it was not called for; those asked for from inside wait for
  // the next one.  The state: 14 width, 15 height, 18 the picture's number, 19 its media time, 20 when it was seen.
  function videoFramesRun(element, now) {
    var frames = WEAK_MAP_GET(videoFrames, element), state = native.mediaState(element), running, i, metadata;
    if (state[18] === 0 || (state[18] === frames.presented && state[20] === frames.seen)) return;
    frames.presented = state[18];
    frames.seen = state[20];
    running = frames.list;
    frames.list = nodeArray();
    frames.running = running;
    for (i = 0; i < running.length; i++) {
      if (running[i].callback === null) continue;
      metadata = { presentationTime: state[20], expectedDisplayTime: now, width: state[14], height: state[15], mediaTime: state[19],
        presentedFrames: state[18], processingDuration: 0 };
      try {
        // As an IDL callback given no this value: undefined.
        REFLECT_APPLY(running[i].callback, undefined, [now, metadata]);
      } catch (e) {
        REFLECT_APPLY(VIDEO_REPORT, g, [e]);
      }
    }
    frames.running = null;
    videoFramesSettle(element, frames);
  }
  native.setVideoFrameHook(function (now) {
    var elements = nodeArray(), i;
    SET_FOR_EACH(videoFramesWaiting, function (element) { elements[elements.length] = element; });
    for (i = 0; i < elements.length; i++) videoFramesRun(elements[i], now);
  });
  function mediaAccessor(P, name, get, set) {
    OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, get: get, set: set, enumerable: true, configurable: true });
  }
  function mediaMethod(P, name, f) {
    OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, value: f, writable: true, enumerable: true, configurable: true });
  }
  function mediaDouble(value, what, name) {
    var n = Number(value);
    if (!isFinite(n)) throw new TypeError("Failed to set the '" + name + "' property on '" + what + "': The provided double value is non-finite.");
    return n;
  }
  function mediaResolve(element, name) {
    var value = element.getAttribute(name);
    if (value === null) return '';
    try { return new mediaURL(value, document.baseURI).href; } catch (e) { return value; }
  }
  function mediaReflectBool(P, name, attribute) {
    mediaAccessor(P, name,
      function () { return this.hasAttribute(attribute); },
      function (value) { if (value) this.setAttribute(attribute, ''); else this.removeAttribute(attribute); });
  }
  function mediaState(element) { return native.mediaState(element); }
  function TimeRanges(token = undefined, data) {
    if (token !== mediaRangesToken) throw new TypeError('Illegal constructor');
    hidden(this, '_r', data);
  }
  OBJECT_DEFINE_PROPERTY(TimeRanges.prototype, 'length', { get: function () { return this._r.length / 2; }, enumerable: true, configurable: true });
  function mediaRangeIndex(ranges, args, which) {
    var index;
    if (args.length < 1) throw new TypeError("Failed to execute '" + which + "' on 'TimeRanges': 1 argument required, but only 0 present.");
    index = Number(args[0]) >>> 0;
    if (index >= ranges._r.length / 2) {
      throw new DOMException("Failed to execute '" + which + "' on 'TimeRanges': There is no range at index " + index + ', as the number of ranges is ' + ranges._r.length / 2 + '.', 'IndexSizeError');
    }
    return index;
  }
  mediaMethod(TimeRanges.prototype, 'start', function start(index) { return this._r[mediaRangeIndex(this, arguments, 'start') * 2]; });
  mediaMethod(TimeRanges.prototype, 'end', function end(index) { return this._r[mediaRangeIndex(this, arguments, 'end') * 2 + 1]; });
  tag(TimeRanges, 'TimeRanges');
  def(g, 'TimeRanges', TimeRanges);
  function MediaError(token = undefined, code, message) {
    if (token !== mediaErrorToken) throw new TypeError('Illegal constructor');
    hidden(this, '_code', code);
    hidden(this, '_message', message);
  }
  OBJECT_DEFINE_PROPERTY(MediaError.prototype, 'code', { get: function () { return this._code; }, enumerable: true, configurable: true });
  OBJECT_DEFINE_PROPERTY(MediaError.prototype, 'message', { get: function () { return this._message; }, enumerable: true, configurable: true });
  [['MEDIA_ERR_ABORTED', 1], ['MEDIA_ERR_NETWORK', 2], ['MEDIA_ERR_DECODE', 3], ['MEDIA_ERR_SRC_NOT_SUPPORTED', 4]].forEach(function (c) {
    OBJECT_DEFINE_PROPERTY(MediaError, c[0], { value: c[1], enumerable: true });
    OBJECT_DEFINE_PROPERTY(MediaError.prototype, c[0], { value: c[1], enumerable: true });
  });
  tag(MediaError, 'MediaError');
  def(g, 'MediaError', MediaError);
  // The counts of a video's pictures since its load (the host's: decoded and dropped, over every engine of the load).
  function VideoPlaybackQuality(token = undefined, time, total, dropped) {
    if (token !== mediaQualityToken) throw new TypeError('Illegal constructor');
    hidden(this, '_time', time);
    hidden(this, '_total', total);
    hidden(this, '_dropped', dropped);
  }
  OBJECT_DEFINE_PROPERTY(VideoPlaybackQuality.prototype, 'creationTime', { get: function () { return this._time; }, enumerable: true, configurable: true });
  OBJECT_DEFINE_PROPERTY(VideoPlaybackQuality.prototype, 'droppedVideoFrames', { get: function () { return this._dropped; }, enumerable: true, configurable: true });
  OBJECT_DEFINE_PROPERTY(VideoPlaybackQuality.prototype, 'totalVideoFrames', { get: function () { return this._total; }, enumerable: true, configurable: true });
  OBJECT_DEFINE_PROPERTY(VideoPlaybackQuality.prototype, 'corruptedVideoFrames', { get: function () { return 0; }, enumerable: true, configurable: true });
  tag(VideoPlaybackQuality, 'VideoPlaybackQuality');
  def(g, 'VideoPlaybackQuality', VideoPlaybackQuality);
  (function () {
    var P = g.HTMLMediaElement.prototype, V = g.HTMLVideoElement.prototype;
    mediaAccessor(P, 'src', function () { return mediaResolve(this, 'src'); }, function (value) { this.setAttribute('src', String(value)); });
    mediaAccessor(P, 'currentSrc', function () { return native.mediaCurrentSrc(this); });
    mediaAccessor(P, 'srcObject',
      function () { var o = mediaSrcObjects.get(this); return o === undefined ? null : o; },
      function (value) {
        if (value === undefined) value = null;
        // A Blob is not one: a page that tries it takes an object URL of the Blob when this throws.
        if (value !== null && !(g.MediaSource && value instanceof g.MediaSource)) {
          throw new TypeError("Failed to set the 'srcObject' property on 'HTMLMediaElement': The provided value is not of type '(MediaSourceHandle or MediaStream)'.");
        }
        if (value === null) mediaSrcObjects.delete(this); else mediaSrcObjects.set(this, value);
        native.mediaCall(this, MEDIA_LOAD, value === null ? 0 : 1);
      });
    mediaAccessor(P, 'crossOrigin',
      function () {
        var value = this.getAttribute('crossorigin');
        if (value === null) return null;
        return value === 'use-credentials' ? 'use-credentials' : 'anonymous';
      },
      function (value) { if (value === null) this.removeAttribute('crossorigin'); else this.setAttribute('crossorigin', String(value)); });
    mediaAccessor(P, 'preload',
      function () {
        var value = this.getAttribute('preload');
        if (value === null) return 'metadata';
        value = value.toLowerCase();
        return value === 'none' || value === 'metadata' ? value : 'auto';
      },
      function (value) { this.setAttribute('preload', String(value)); });
    mediaAccessor(P, 'networkState', function () { return mediaState(this)[1]; });
    mediaAccessor(P, 'readyState', function () { return mediaState(this)[2]; });
    mediaAccessor(P, 'seeking', function () { return mediaState(this)[5] !== 0; });
    mediaAccessor(P, 'paused', function () { return mediaState(this)[3] !== 0; });
    mediaAccessor(P, 'ended', function () { return mediaState(this)[4] !== 0; });
    mediaAccessor(P, 'duration', function () { return mediaState(this)[7]; });
    mediaAccessor(P, 'currentTime',
      function () { return mediaState(this)[6]; },
      function (value) { native.mediaCall(this, MEDIA_SEEK, mediaDouble(value, 'HTMLMediaElement', 'currentTime')); });
    mediaAccessor(P, 'playbackRate',
      function () { return mediaState(this)[8]; },
      function (value) { native.mediaCall(this, MEDIA_RATE, mediaDouble(value, 'HTMLMediaElement', 'playbackRate')); });
    mediaAccessor(P, 'defaultPlaybackRate',
      function () { return mediaState(this)[9]; },
      function (value) { native.mediaCall(this, MEDIA_DEFAULT_RATE, mediaDouble(value, 'HTMLMediaElement', 'defaultPlaybackRate')); });
    mediaAccessor(P, 'preservesPitch',
      function () { return mediaState(this)[12] !== 0; },
      function (value) { native.mediaCall(this, MEDIA_PRESERVES_PITCH, value ? 1 : 0); });
    mediaAccessor(P, 'volume',
      function () { return mediaState(this)[10]; },
      function (value) {
        var n = mediaDouble(value, 'HTMLMediaElement', 'volume');
        if (n < 0 || n > 1) {
          throw new DOMException("Failed to set the 'volume' property on 'HTMLMediaElement': A volume lies from 0 to 1, and " + n + ' does not.', 'IndexSizeError');
        }
        native.mediaCall(this, MEDIA_VOLUME, n);
      });
    mediaAccessor(P, 'muted',
      function () {
        var state = mediaState(this);
        return state[0] === 0 ? this.hasAttribute('muted') : state[11] !== 0;
      },
      function (value) { native.mediaCall(this, MEDIA_MUTED, value ? 1 : 0); });
    mediaReflectBool(P, 'autoplay', 'autoplay');
    mediaReflectBool(P, 'loop', 'loop');
    mediaReflectBool(P, 'controls', 'controls');
    mediaReflectBool(P, 'defaultMuted', 'muted');
    mediaAccessor(P, 'buffered', function () { return new TimeRanges(mediaRangesToken, native.mediaRanges(this, MEDIA_BUFFERED)); });
    mediaAccessor(P, 'seekable', function () { return new TimeRanges(mediaRangesToken, native.mediaRanges(this, MEDIA_SEEKABLE)); });
    mediaAccessor(P, 'played', function () { return new TimeRanges(mediaRangesToken, native.mediaRanges(this, MEDIA_PLAYED)); });
    mediaAccessor(P, 'error', function () {
      var code = mediaState(this)[13], current;
      if (code === 0) { mediaErrors.delete(this); return null; }
      current = mediaErrors.get(this);
      if (current && current.code === code) return current.object;
      current = { code: code, object: new MediaError(mediaErrorToken, code, native.mediaErrorMessage(this)) };
      mediaErrors.set(this, current);
      return current.object;
    });
    mediaMethod(P, 'load', function load() { native.mediaCall(this, MEDIA_LOAD, -1); });
    mediaMethod(P, 'pause', function pause() { native.mediaCall(this, MEDIA_PAUSE, 0); });
    mediaMethod(P, 'fastSeek', function fastSeek(time) { native.mediaCall(this, MEDIA_SEEK, mediaDouble(time, 'HTMLMediaElement', 'fastSeek')); });
    mediaMethod(P, 'getStartDate', function getStartDate() { return new Date(NaN); });
    mediaMethod(P, 'play', function play() {
      var element = this;
      return new SAFE_PROMISE(function (resolve, reject) {
        var entry = [resolve, reject], list = mediaPending.get(element), at;
        if (!list) { list = []; mediaPending.set(element, list); }
        list.push(entry);
        try {
          native.mediaCall(element, MEDIA_PLAY, 0);
        } catch (e) {
          list = mediaPending.get(element);
          at = list ? list.indexOf(entry) : -1;
          if (at >= 0) list.splice(at, 1);
          reject(e);
        }
      });
    });
    mediaAccessor(V, 'videoWidth', function () { return mediaState(this)[14]; });
    mediaAccessor(V, 'videoHeight', function () { return mediaState(this)[15]; });
    mediaMethod(V, 'getVideoPlaybackQuality', function getVideoPlaybackQuality() {
      var state = mediaState(this);
      return new VideoPlaybackQuality(mediaQualityToken, PERFORMANCE_NOW ? PERFORMANCE_NOW() : Date.now() - mediaStart, state[16], state[17]);
    });
    mediaMethod(V, 'requestVideoFrameCallback', function requestVideoFrameCallback(callback) {
      var element = videoReceiver(this), frames, state, handle;
      if (arguments.length < 1) throw new TypeError("Failed to execute 'requestVideoFrameCallback' on 'HTMLVideoElement': 1 argument required, but only 0 present.");
      if (typeof callback !== 'function') throw new TypeError("Failed to execute 'requestVideoFrameCallback' on 'HTMLVideoElement': parameter 1 is not of type 'Function'.");
      frames = videoFramesOf(element);
      // The picture shown when it begins to wait is not a new one.
      if (!SET_HAS(videoFramesWaiting, element)) {
        native.mediaCall(element, MEDIA_FRAMES, 1);
        state = native.mediaState(element);
        frames.presented = state[18];
        frames.seen = state[20];
        SET_ADD(videoFramesWaiting, element);
      }
      handle = frames.next++;
      frames.list[frames.list.length] = { __proto__: null, handle: handle, callback: callback };
      return handle;
    });
    mediaMethod(V, 'cancelVideoFrameCallback', function cancelVideoFrameCallback(handle) {
      var element = videoReceiver(this), frames, i;
      if (arguments.length < 1) throw new TypeError("Failed to execute 'cancelVideoFrameCallback' on 'HTMLVideoElement': 1 argument required, but only 0 present.");
      handle = handle >>> 0;
      frames = WEAK_MAP_GET(videoFrames, element);
      if (frames === undefined) return;
      for (i = frames.list.length - 1; i >= 0; i--) if (frames.list[i].handle === handle) ARRAY_SPLICE(frames.list, i, 1);
      // Also one taken to be called and not called yet.
      if (frames.running !== null) {
        for (i = 0; i < frames.running.length; i++) if (frames.running[i].handle === handle) frames.running[i].callback = null;
      } else {
        videoFramesSettle(element, frames);
      }
    });
    mediaAccessor(V, 'poster', function () { return mediaResolve(this, 'poster'); }, function (value) { this.setAttribute('poster', String(value)); });
    mediaReflectBool(V, 'playsInline', 'playsinline');
  })();
  // ---- MediaCapabilities (decodingInfo): the answer is the browser's type check (mediaDecoding) for each configuration given.
  function mediaCapUnsigned(value, bits) {
    var n = Number(value);
    if (!isFinite(n)) return 0;
    n = n < 0 ? Math.ceil(n) : Math.floor(n);
    n = n % Math.pow(2, bits);
    return n < 0 ? n + Math.pow(2, bits) : n;
  }
  function mediaCapRequired(dictionary, name, what) {
    if (dictionary[name] === undefined) throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': Failed to read the '" + name + "' property from '" + what + "': Required member is undefined.");
    return dictionary[name];
  }
  // How many codecs the codecs parameter of a media type names (0 when it has none).
  function mediaCapCodecs(text) {
    var parts = text.split(';'), i, at, name, value, items, count;
    for (i = 1; i < parts.length; i++) {
      at = parts[i].indexOf('=');
      if (at < 0) continue;
      name = parts[i].slice(0, at).trim().toLowerCase();
      if (name !== 'codecs') continue;
      value = parts[i].slice(at + 1).trim();
      if (value.charAt(0) === '"') value = value.slice(1, value.lastIndexOf('"') > 0 ? value.lastIndexOf('"') : value.length).replace(/\\(.)/g, '$1');
      items = value.split(',');
      count = 0;
      for (at = 0; at < items.length; at++) if (items[at].trim() !== '') count++;
      return count;
    }
    return 0;
  }
  function mediaCapType(text, majors, what) {
    var match = /^\s*([^\/\s;]+)\s*\//.exec(text);
    if (!match || majors.indexOf(match[1].toLowerCase()) < 0 || mediaCapCodecs(text) !== 1) {
      throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': The " + what + " configuration dictionary has an invalid contentType.");
    }
  }
  function mediaCapDictionary(value, what) {
    if (value === null || (typeof value !== 'object' && typeof value !== 'function')) {
      throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': The " + what + " configuration dictionary is not an object.");
    }
    return value;
  }
  function mediaCapVideo(config) {
    var video = mediaCapDictionary(config, 'video'), copy = {};
    copy.contentType = String(mediaCapRequired(video, 'contentType', 'VideoConfiguration'));
    copy.width = mediaCapUnsigned(mediaCapRequired(video, 'width', 'VideoConfiguration'), 32);
    copy.height = mediaCapUnsigned(mediaCapRequired(video, 'height', 'VideoConfiguration'), 32);
    copy.bitrate = mediaCapUnsigned(mediaCapRequired(video, 'bitrate', 'VideoConfiguration'), 64);
    copy.framerate = Number(mediaCapRequired(video, 'framerate', 'VideoConfiguration'));
    if (!isFinite(copy.framerate) || copy.framerate <= 0) {
      throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': The framerate is not a finite number above 0.");
    }
    mediaCapType(copy.contentType, ['video', 'application'], 'video');
    return copy;
  }
  function mediaCapAudio(config) {
    var audio = mediaCapDictionary(config, 'audio'), copy = {};
    copy.contentType = String(mediaCapRequired(audio, 'contentType', 'AudioConfiguration'));
    if (audio.channels !== undefined) copy.channels = String(audio.channels);
    if (audio.bitrate !== undefined) copy.bitrate = mediaCapUnsigned(audio.bitrate, 64);
    if (audio.samplerate !== undefined) copy.samplerate = mediaCapUnsigned(audio.samplerate, 32);
    mediaCapType(copy.contentType, ['audio', 'application'], 'audio');
    return copy;
  }
  function mediaCapDecode(config) {
    var type, video, audio, use, answer = 7, copy = {};
    config = mediaCapDictionary(config, 'MediaDecodingConfiguration');
    type = config.type;
    if (type === undefined) throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': Failed to read the 'type' property from 'MediaDecodingConfiguration': Required member is undefined.");
    type = String(type);
    if (type !== 'file' && type !== 'media-source' && type !== 'webrtc') {
      throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': The provided value '" + type + "' is not a valid enum value of type MediaDecodingType.");
    }
    if (config.video === undefined && config.audio === undefined) {
      throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': The configuration dictionary has neither 'video' nor 'audio' specified.");
    }
    copy.type = type;
    if (config.video !== undefined) { video = mediaCapVideo(config.video); copy.video = video; }
    if (config.audio !== undefined) { audio = mediaCapAudio(config.audio); copy.audio = audio; }
    if (type === 'webrtc' || config.keySystemConfiguration !== undefined) answer = 0;
    use = type === 'media-source' ? 1 : 0;
    if (answer !== 0 && video) answer &= native.mediaDecoding(video.contentType, use, 1, video.width, video.height, video.framerate);
    // Sound has no bit of its own for power efficiency (4): only the video decides it.
    if (answer !== 0 && audio) answer &= native.mediaDecoding(audio.contentType, use, 2, 0, 0, 0) | 4;
    return {
      supported: (answer & 1) !== 0,
      smooth: (answer & 2) !== 0,
      powerEfficient: video !== undefined && (answer & 5) === 5,
      keySystemAccess: null,
      configuration: copy
    };
  }
  class MediaCapabilities {
    constructor(token = undefined) {
      if (token !== mediaCapabilitiesToken) throw new TypeError('Illegal constructor');
    }
    decodingInfo(configuration) {
      try {
        if (!(this instanceof MediaCapabilities)) throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': Illegal invocation");
        if (arguments.length < 1) throw new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': 1 argument required, but only 0 present.");
        return PROMISE_RESOLVE(mediaCapDecode(configuration));
      } catch (e) {
        return PROMISE_REJECT(e);
      }
    }
  }
  tag(MediaCapabilities, 'MediaCapabilities');
  def(g, 'MediaCapabilities', MediaCapabilities);
  (function () {
    var capabilities = new MediaCapabilities(mediaCapabilitiesToken);
    var N = g.Navigator ? g.Navigator.prototype : Object.getPrototypeOf(g.navigator);
    OBJECT_DEFINE_PROPERTY(N, 'mediaCapabilities', { get: Object.getOwnPropertyDescriptor({ get mediaCapabilities() { NAVIGATOR_CHECK(this); return capabilities; } }, 'mediaCapabilities').get, enumerable: true, configurable: true });
  })();
  function Audio(src = undefined) {
    var audio;
    if (!new.target) throw new TypeError("Failed to construct 'Audio': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
    audio = document.createElement('audio');
    audio.preload = 'auto';
    if (src !== undefined) audio.src = src;
    return audio;
  }
  Audio.prototype = g.HTMLAudioElement.prototype;
  def(g, 'Audio', Audio);
