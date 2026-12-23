// Measures online play: how long it takes to remember a state, to go back after a wrong guess and to
// run the frames again, with the made-up disc and two players in Exhibition.
//   node port/tests/recovery.mjs [--slower 6] [--back 2] [--from 2600] [--frames 1500] [--alone]
// In the browser the times contain all WebGL calls, but neither the work of the graphics processor
// nor the network. --slower makes the browser run the processor that many times slower. With --alone
// the game runs in Node without pictures. Needs `port/build.py online`.
import { readFileSync } from 'node:fs';
import { parseArgs } from 'node:util';

import { openBrowser, serve } from './browser.mjs';
import { makeDisc } from './fake-disc.js';
import { timeRecoveries } from './guesses.js';
import { HeadlessOnlineGame, words } from './headless.mjs';
import { crowd, presses } from './presses.mjs';
import { readTables } from './tables.mjs';

const { values: options } = parseArgs({
  options: {
    slower: { type: 'string', default: '1' }, back: { type: 'string', default: '2' }, from: { type: 'string', default: '2600' },
    frames: { type: 'string', default: '1500' }, alone: { type: 'boolean', default: false },
  },
});
const SEED = 8, from = Number(options.from), to = from + Number(options.frames), back = Number(options.back);
const states = crowd(presses(SEED, to + 20, { mode: 'exhibition' }), to + 20, { seed: SEED, players: 2, mode: 'exhibition' });
const inputs = (frame) => words(states[frame]);

async function alone() {
  const module = new WebAssembly.Module(readFileSync(new URL('../../build/port/online.wasm', import.meta.url)));
  const game = new HeadlessOnlineGame(module, { seed: SEED, contents: makeDisc(readTables(), { heavy: true }) });
  await game.start();
  while (game.frames < from) {
    game.step(...inputs(game.frames));
    game.confirm(game.frames);
  }
  return timeRecoveries(game, inputs, { to, back, draw: false });
}

async function inBrowser() {
  const server = await serve(), browser = await openBrowser({ checks: false }), page = await browser.newPage();
  await page.goto(`${server.url}/port/tests/game.html?online&heavy&draw=60&clock=${SEED}`);
  await page.waitForFunction(() => window.ready);
  await page.evaluate((tables) => window.start(tables), readTables());
  const all = Array.from({ length: to + 20 }, (_, frame) => inputs(frame).map(String));
  await page.evaluate((job) => window.play(...job), [[from], all]);
  const devtools = await page.context().newCDPSession(page);
  await devtools.send('Emulation.setCPUThrottlingRate', { rate: Number(options.slower) });
  const times = await page.evaluate((job) => window.recover(...job), [to, all, { back }]);
  await browser.close();
  server.close();
  return times;
}

const times = await (options.alone ? alone() : inBrowser());
const describe = (name, list) => {
  const sorted = [...list].sort((a, b) => a - b), at = (part) => sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * part))].toFixed(2);
  console.log(`${name.padEnd(40)} median ${at(0.5)} ms, 95 % below ${at(0.95)} ms, 99 % below ${at(0.99)} ms, longest ${at(1)} ms`);
};
const picture = options.alone ? '' : ' with its picture', late = times.turn.filter((time) => time > 1000 / 60).length;
console.log(`Frames ${from} to ${to}, ${options.alone ? 'in Node without pictures' : `processor slowed down ${options.slower} times`}`);
describe(`A frame${picture}`, times.frame);
describe('Remembering a state', times.keep);
describe(`Going back ${back} frames`, times.back);
describe('One frame again, without a picture', times.again);
describe('The whole correction', times.recovery);
describe('The correction and the next frame', times.turn);
console.log(`${late} of ${times.turn.length} corrections with the next frame took longer than 1/60 second`);
process.exit(0);
