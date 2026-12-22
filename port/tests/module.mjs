// Starts the test build of the game with stand-ins for everything the page provides.
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

export const module = new WebAssembly.Module(
  readFileSync(fileURLToPath(new URL('../../build/port/tests.wasm', import.meta.url))));

export function start(overrides = {}) {
  const messages = [], saved = [];
  let instance;
  const bytes = () => new Uint8Array(instance.exports.memory.buffer);
  const text = (at, length) => Buffer.from(instance.exports.memory.buffer, at, length).toString('latin1');
  const env = {
    log: (at, length) => { messages.push(text(at, length).replace(/\n$/, '')); },
    fatal: (at, length) => { throw new Error(text(at, length)); },
    clock: () => Date.UTC(2005, 7, 29),
    save_module: (number, from, length) => { saved[number] = bytes().slice(from, from + length); },
    restore_module: (number, to) => { bytes().set(saved[number], to); },
    ...overrides,
  };
  for (const { name } of WebAssembly.Module.imports(module)) {
    env[name] ??= () => 0;
  }
  instance = new WebAssembly.Instance(module, { env });
  return { exports: instance.exports, messages };
}
