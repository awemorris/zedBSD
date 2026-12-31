// Turns the TypeScript files of the WebGPU conformance suite into JavaScript with the host's Babel
// (preset-typescript only), for tests/browser-webgpu-cts.py prepare.  Standard input holds one line
// "source<TAB>destination" for each file; standard output gets one line "source<TAB>why" for each
// file that could not be turned.  The exit status is 0 when every file was turned and 1 otherwise.
//
// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
'use strict';

const fs = require('fs');
const path = require('path');
const babel = require('@babel/core');
const preset = require('@babel/preset-typescript');

// Turns one file, writing it under a temporary name first so that a cut-off run leaves no half file.
function turn(source, destination) {
  const output = babel.transformSync(fs.readFileSync(source, 'utf8'), {
    filename: source,
    presets: [preset],
    babelrc: false,
    configFile: false,
    compact: false,
    retainLines: true,
    sourceMaps: false,
  });
  fs.mkdirSync(path.dirname(destination), { recursive: true });
  fs.writeFileSync(destination + '.new', output.code + '\n');
  fs.renameSync(destination + '.new', destination);
}

let failed = 0;
for (const line of fs.readFileSync(0, 'utf8').split('\n')) {
  if (line === '') {
    continue;
  }
  const [source, destination] = line.split('\t');
  try {
    turn(source, destination);
  } catch (error) {
    failed++;
    process.stdout.write(source + '\t' + String(error.message).split('\n')[0] + '\n');
  }
}
process.exit(failed === 0 ? 0 : 1);
