// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- createImageBitmap: the picture of an image source, taken at the call and given as an ImageBitmap in a task of its own (HTML
  // Standard, "ImageBitmap").  The picture is made by native.bitmapMake (bind/image-bitmap.c); every error rejects the promise.
  if (typeof g.ImageBitmap === 'function') (function () {
    var O = "Failed to execute 'createImageBitmap' on 'Window': ";
    var COLOR_SPACES = ['default', 'none'], ORIENTATIONS = ['from-image', 'flipY', 'none'], ALPHAS = ['default', 'premultiply', 'none'];
    var QUALITIES = ['pixelated', 'low', 'medium', 'high'];
    function fail(name, message) { return new SAFE_DOM_EXCEPTION(O + message, name); }
    // A member of an enumeration: its text, which has to be one of the words.
    function word(value, words, type) {
      var text = `${value}`;
      if (words.indexOf(text) < 0) throw new TypeError(O + "The provided value '" + text + "' is not a valid enum value of type " + type + '.');
      return text;
    }
    // An [EnforceRange] unsigned long: a finite number that is, once truncated, from 0 to 2^32 - 1.
    function size(value, name) {
      var n = Math.trunc(+value);
      if (!(n >= 0 && n <= 4294967295)) throw new TypeError(O + "Failed to read the '" + name + "' property from 'ImageBitmapOptions': Value is outside the range of an unsigned long.");
      return n + 0;
    }
    // The options, their members read in the order of their names.
    function optionsOf(options) {
      var o = { flip: false, straight: false, width: 0, height: 0, quality: 1, asked: [] }, value;
      if (options === undefined || options === null) return o;
      if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError(O + "The provided value is not of type 'ImageBitmapOptions'.");
      value = options.colorSpaceConversion;
      if (value !== undefined) word(value, COLOR_SPACES, 'ColorSpaceConversion');
      value = options.imageOrientation;
      if (value !== undefined) o.flip = word(value, ORIENTATIONS, 'ImageOrientation') === 'flipY';
      value = options.premultiplyAlpha;
      if (value !== undefined) o.straight = word(value, ALPHAS, 'PremultiplyAlpha') === 'none';
      value = options.resizeHeight;
      if (value !== undefined) { o.height = size(value, 'resizeHeight'); o.asked.push(o.height); }
      value = options.resizeQuality;
      if (value !== undefined) o.quality = QUALITIES.indexOf(word(value, QUALITIES, 'ResizeQuality'));
      value = options.resizeWidth;
      if (value !== undefined) { o.width = size(value, 'resizeWidth'); o.asked.push(o.width); }
      return o;
    }
    // What the source is: an ImageData's pixels, a Blob's bytes, or a picture of the page (a TypeError otherwise).
    function sourceOf(image) {
      var data = native.shared.imageDataOf(image), blob;
      if (data !== undefined) return { source: null, bytes: data.data, width: data.width, height: data.height };
      blob = native.shared.blobRecord(image);
      if (blob !== null) return { source: null, bytes: blob.bytes, width: 0, height: 0, blob: true };
      if (!native.bitmapIsSource(image)) throw new TypeError(O + "The provided value is not of type '(Blob or HTMLCanvasElement or HTMLImageElement or HTMLVideoElement or ImageBitmap or ImageData or OffscreenCanvas)'.");
      return { source: image, bytes: undefined, width: 0, height: 0 };
    }
    def(g, 'createImageBitmap', { createImageBitmap: function createImageBitmap(image) {
      var count = arguments.length, rect = [0, 0, 0, 0], cropped, source, options, bitmap, i;
      function make() {
        return native.bitmapMake(source.source, source.bytes, source.width, source.height, cropped, rect[0], rect[1], rect[2], rect[3], options.width, options.height, options.quality, options.flip, options.straight);
      }
      try {
        if (count < 1) throw new TypeError(O + '1 argument required, but only 0 present.');
        if (count > 6) count = 6;
        if (count === 3 || count === 4) throw new TypeError(O + 'Valid arities are: [1, 2, 5, 6], but ' + count + ' arguments provided.');
        source = sourceOf(image);
        cropped = count >= 5;
        for (i = 0; cropped && i < 4; i++) rect[i] = (+arguments[i + 1]) | 0;
        options = optionsOf(arguments[cropped ? 5 : 1]);
        if (cropped && (rect[2] === 0 || rect[3] === 0)) throw new RangeError(O + 'The crop rect size is zero.');
        if (options.asked.indexOf(0) >= 0) throw fail('InvalidStateError', 'The resize size is zero.');
        // A picture of the page is taken now; a Blob's image file is decoded in the task.
        if (!source.blob) bitmap = make();
      } catch (e) { return PROMISE_REJECT(e); }
      return new SAFE_PROMISE(function (resolve, reject) {
        SET_TIMEOUT(function () {
          try {
            resolve(source.blob ? make() : bitmap);
          } catch (e) { reject(e); }
        }, 0);
      });
    } }.createImageBitmap);
  })();
