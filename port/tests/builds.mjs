// Compares the speed of two or more builds, more exactly than a browser can:
//   node port/tests/builds.mjs before.wasm build/port/game.wasm [--rounds 5]
// All builds play the same 900 frames of a match, as speed.mjs does, in turns. Drawing is not part
// of the numbers.
import { readFileSync } from 'node:fs';
import { parseArgs } from 'node:util';

import { makeDisc } from './fake-disc.js';
import { HeadlessGame } from './headless.mjs';
import { presses } from './presses.mjs';
import { readTables } from './tables.mjs';

const { values: options, positionals: files } = parseArgs({ options: { rounds: { type: 'string', default: '5' } }, allowPositionals: true });
const FROM = 1500, TO = 2400;
const contents = makeDisc(readTables(), { heavy: true }), press = presses(0, TO);
// An online build is like the others until something asks for its state.
const build = class extends HeadlessGame { imports() { return { ...super.imports(), grown() {} }; } };
const builds = files.map((file) => ({ file, module: new WebAssembly.Module(readFileSync(file)), times: [] }));

for (let round = 0; round < Number(options.rounds); round++) {
  for (const { module, times } of builds) {
    const game = new build(module, { contents });
    await game.start();
    let started = 0;
    for (let frame = 0; frame < TO; frame++) {
      started = frame === FROM ? performance.now() : started;
      game.play(press[frame] ?? 0);
    }
    times.push((performance.now() - started) / (TO - FROM));
  }
}
for (const { file, times } of builds) {
  times.sort((a, b) => a - b);
  console.log(`${file}: ${times[times.length >> 1].toFixed(3)} ms per frame, at best ${times[0].toFixed(3)} ms`);
}
process.exit(0);
