// Plays the made-up match with the port and with the original compiler's code at the same time and
// compares all of the game's memory after every frame:
//   python3 port/build.py && python3 port/build.py compare && node port/tests/compare.mjs
//     [--frames 3000]   how many
//     [--from 0]        play this many frames without comparing them
//     [--seed 0]        which random buttons to press, 0 for none
//     [--minigame 0]    play this minigame, from 1 to 7, instead of the match that the title shows
//     [--challenge]     play Challenge Mode
//     [--console]       with the console's arithmetic instead of the port's: it multiplies and adds
//                       in one step, and its square roots start with a rough estimate
//     [--repeat 2]      how often to report the same function
// Both versions start every frame from the same state. If they differ afterwards, this finds the
// function that is responsible, reports it, and goes on with the port's result.
import { readFileSync } from 'node:fs';
import { parseArgs } from 'node:util';

import { ESTIMATE, FUSED, HeadlessGame, SKINNING, commandDifferences, describe, differences, functions } from './original.mjs';
import { presses } from './presses.mjs';

const { values: options } = parseArgs({
  options: {
    frames: { type: 'string', default: '3000' }, from: { type: 'string', default: '0' }, seed: { type: 'string', default: '0' },
    minigame: { type: 'string', default: '0' }, challenge: { type: 'boolean', default: false },
    console: { type: 'boolean', default: false }, repeat: { type: 'string', default: '2' },
  },
});
const [frames, from, seed, minigame, repeat] = [options.frames, options.from, options.seed, options.minigame, options.repeat].map(Number);
const ways = options.console ? FUSED | ESTIMATE : 0;
const module = new WebAssembly.Module(readFileSync(new URL('../../build/port/compare.wasm', import.meta.url)));

// One game with the port's code, one with the original's, and one that stays a frame behind.
async function start() {
  const game = new HeadlessGame(module, { seed, minigame, original: { ways } });
  await game.start();
  return game;
}
const port = await start(), original = await start(), behind = await start();
port.original.use([]);
behind.original.use([]);
if (from > 0) {
  original.original.use([]);
}
const both = original.original.both;
let enabled = new Set(both);
const reached = new Set(), reports = new Map(), press = presses(seed, frames, { minigame, challenge: options.challenge });

const unused = new Set(); // addresses that the port does not store, see SKINNING

const float = new DataView(new ArrayBuffer(4));
const show = (word) => {
  float.setUint32(0, word);
  const value = float.getFloat32(0), size = Math.abs(value);
  return `0x${word.toString(16)}${size > 1e-6 && size < 1e7 ? ` (${+value.toPrecision(9)})` : ''}`;
};

// Repeats a frame with the original's version of the given functions.
function attempt(ids, buttons) {
  original.copy(behind);
  original.original.configure(ways);
  original.exports.original_reset();
  original.original.use(ids);
  return step(buttons);
}

function step(buttons) {
  try {
    original.play(buttons);
  } catch (error) {
    return error;
  }
  const found = differences(port, original, { unused });
  for (const [at, x, y] of commandDifferences(port.commands(), original.commands())) {
    found.push([`graphics command byte ${at}`, x, y]);
  }
  return found.length ? found : null;
}

// The function that causes a difference, and what is different with only this one.
function culprit(candidates, buttons) {
  let low = 0, high = candidates.length; // none is fine, all are not
  while (high - low > 1) {
    const middle = (low + high) >> 1;
    attempt(candidates.slice(0, middle), buttons) ? high = middle : low = middle;
  }
  const id = candidates[low];
  let alone = attempt([id], buttons);
  if (SKINNING.includes(functions[id].name) && Array.isArray(alone)) {
    alone.filter(([, x]) => x === 0).forEach(([address]) => unused.add(address));
    alone = alone.filter(([, x]) => x !== 0);
    if (!alone.length) {
      return { id, result: null };
    }
  }
  return { id, alone, result: alone ?? attempt(candidates.slice(0, high), buttons) };
}

function report(frame, { id, alone, result }) {
  const f = functions[id], count = (reports.get(id) ?? 0) + 1;
  reports.set(id, count);
  if (count <= repeat) {
    console.log(`frame ${frame}: ${f.name} (${f.file})${alone ? '' : ', together with others'}`);
    if (result instanceof Error) {
      console.log(`    ${result.message}`);
    } else {
      for (const [address, x, y] of result.slice(0, 5)) {
        console.log(`    ${typeof address === 'string' ? address : describe(address)}: port ${show(x)}, original ${show(y)}`);
      }
      if (result.length > 5) {
        console.log(`    and ${result.length - 5} more`);
      }
    }
  }
}

let started = Date.now();
for (let frame = 0; frame < frames; frame++) {
  const buttons = press[frame] ?? 0;
  port.play(buttons);
  if (port.restartCode !== undefined) {
    console.log(`frame ${frame}: the game restarted`);
    break;
  }
  if (frame < from) {
    behind.play(buttons);
    original.play(buttons);
    if (frame === from - 1) {
      original.original.use([...enabled]);
      original.original.forget();
      started = Date.now();
    }
    continue;
  }
  let result = step(buttons);
  const ran = original.original.reached().filter((f) => enabled.has(f.id)).map((f) => f.id);
  original.original.forget();
  ran.forEach((id) => reached.add(id));
  if (result) {
    let candidates = ran;
    for (let n = 0; result && n < 12 && candidates.length; n++) {
      const found = culprit(candidates, buttons);
      if (!found.result) {
        result = attempt(candidates, buttons);
        continue;
      }
      report(frame, found);
      candidates = candidates.filter((id) => id !== found.id);
      if (reports.get(found.id) >= repeat) {
        enabled.delete(found.id);
      }
      result = candidates.length ? attempt(candidates, buttons) : null;
    }
    original.copy(port);
    original.original.configure(ways);
    original.exports.original_reset();
    original.original.use([...enabled]);
    original.original.forget();
  }
  behind.play(buttons);
}
console.log(`${frames - from} frames in ${Math.round((Date.now() - started) / 1000)} s. `
  + `${reached.size} functions ran, ${reports.size} of them differ: ${[...reports.keys()].map((id) => functions[id].name).join(' ')}`);
