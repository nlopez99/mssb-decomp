// Measures how long the frames of a match take, with the made-up disc:
//   node port/tests/speed.mjs [--slower 6] [--from 1500] [--frames 900] [--light] [--flat 0]
// --slower makes the browser run the processor that many times slower, like in a cheap phone.
// Players and stadiums are as large as the real ones, unless --light is given. The graphics
// processor is not part of the numbers. Needs builds of the web page and Playwright.
import { parseArgs } from 'node:util';

import { openBrowser, serve } from './browser.mjs';
import { readTables } from './tables.mjs';

const { values: options } = parseArgs({
  options: {
    slower: { type: 'string', default: '1' }, from: { type: 'string', default: '1500' }, frames: { type: 'string', default: '900' },
    light: { type: 'boolean', default: false }, flat: { type: 'string' }, clock: { type: 'string', default: '0' },
  },
});
const from = Number(options.from), to = from + Number(options.frames);
const START = 0x1000, A = 0x100;
const presses = {};
for (let frame = 200; frame < 845; frame += 60) { // to the title, and to the match that the game shows by itself
  for (let i = 0; i < 4; i++) {
    presses[frame + i] = Math.floor(frame / 60) % 2 ? START : A;
  }
}

const server = await serve(), browser = await openBrowser({ checks: false }), page = await browser.newPage();
await page.goto(`${server.url}/port/tests/game.html?draw=60&clock=${options.clock}${options.light ? '' : '&heavy'}`);
await page.waitForFunction(() => window.ready);
await page.evaluate((tables) => window.start(tables), readTables());
const { error } = await page.evaluate(([end, press]) => window.run(end, press), [from, presses]);
if (error) {
  throw new Error(error);
}
if (options.flat !== undefined) {
  await page.evaluate((limit) => window.game.exports.gpu_set_flat_limit(limit), Number(options.flat));
}
const devtools = await page.context().newCDPSession(page);
await devtools.send('Emulation.setCPUThrottlingRate', { rate: Number(options.slower) });

const { program, drawing, amounts } = await page.evaluate(async (to) => {
  const { game } = window, { renderer } = game, { gl, stats } = renderer;
  const program = [], drawing = [], play = renderer.play.bind(renderer), before = { ...stats }, first = game.frames;
  let spent = 0;
  renderer.play = (...values) => {
    const started = performance.now();
    play(...values);
    spent += performance.now() - started;
  };
  while (game.frames < to) {
    game.finishReads(true);
    spent = 0;
    const started = performance.now();
    game.frame(true);
    const all = performance.now() - started;
    program.push(all - spent);
    drawing.push(spent);
    if (game.frames % 4 === 0) { // the browser's own work must not pile up
      gl.finish();
      await new Promise((done) => setTimeout(done, 4));
    }
  }
  const frames = to - first;
  return { program, drawing, amounts: Object.fromEntries(Object.keys(stats).map((name) => [name, (stats[name] - before[name]) / frames])) };
}, to);

const describe = (name, times) => {
  const sorted = [...times].sort((a, b) => a - b), at = (part) => sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * part))].toFixed(1);
  console.log(`${name.padEnd(22)} median ${at(0.5)} ms, 95 % below ${at(0.95)} ms, 99 % below ${at(0.99)} ms, longest ${at(1)} ms`);
};
console.log(`Frames ${from} to ${to}, processor slowed down ${options.slower} times${options.light ? ', light models' : ''}`);
describe('The game', program);
describe('Commands to the GPU', drawing);
const all = program.map((time, i) => time + drawing[i]);
describe('Together', all);
console.log(`${all.filter((time) => time > 1000 / 59.94).length} of ${all.length} frames took longer than 1/60 second`);
console.log(`Per frame: ${amounts.draws.toFixed(0)} draw calls, ${(amounts.indices / 3).toFixed(0)} triangles, ${(amounts.uploaded / 1024).toFixed(0)} KB sent to the GPU`);
await browser.close();
server.close();
