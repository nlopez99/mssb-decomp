// Runs every test function in port/tests/*.guest.c, each in a new instance.
import assert from 'node:assert/strict';
import test from 'node:test';

import { module, start } from './module.mjs';

for (const { name } of WebAssembly.Module.exports(module)) {
  if (!name.startsWith('test_')) continue;
  test(name.slice(5).replaceAll('_', ' '), () => {
    const { exports, messages } = start();
    exports[name]();
    assert.deepEqual(messages, []);
  });
}
