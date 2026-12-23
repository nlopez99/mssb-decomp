// Online play: a game that guesses and goes back has to be the same as one that knows everything,
// on both computers. See port/README.md#online-play.
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readFileSync, readdirSync } from 'node:fs';
import { after, before, test } from 'node:test';

import { openBrowser, serve } from './browser.mjs';
import { vectorCalculations } from './code.mjs';
import { makeDisc } from './fake-disc.js';
import { Guesses, random } from './guesses.js';
import { HeadlessOnlineGame, Memory, addresses, words } from './headless.mjs';
import { ConsoleMemory, timelineCore } from '../web/online.js';
import { crowd, presses } from './presses.mjs';
import { readTables } from './tables.mjs';

const module = new WebAssembly.Module(readFileSync(new URL('../../build/port/online.wasm', import.meta.url)));
const START = 0x1000, A = 0x100, B = 0x200, X = 0x400;
const GAME = [0x40000, 0x2000000]; // all of the game's memory but the stack
const EVERY = 50; // frames from one comparison to the next

// The words for step() in every frame of a game that two people play.
function match(frames, { seed = 1, ...options }) {
  const all = crowd(presses(seed, frames, options), frames, { seed, players: 2, mode: options.mode });
  return (frame) => words(all[frame]);
}

// A game that writes down everything that others notice.
async function start(options) {
  const sound = createHash('sha256'), seen = { sums: [], saved: false };
  const game = new HeadlessOnlineGame(module, {
    ...options, sound: (samples) => sound.update(samples), cardWritten: () => { seen.saved = true; },
  });
  await game.start();
  const result = () => ({
    ...seen, sound: sound.copy().digest('hex'), card: createHash('sha256').update(game.parts.card).digest('hex'),
    memory: createHash('sha256').update(game.memory.bytes.subarray(Memory.host(GAME[1] - 1, 1), Memory.host(GAME[0], 1) + 1)).digest('hex'),
  });
  return { game, seen, result };
}

// Plays the same game on a computer that knows all inputs, and on two that each get the other
// player's late. One of these also calculates without vectors, like some phones. Returns what the
// first one saw, and how often the others went back.
async function compare(frames, inputs, options) {
  const plain = await start(options), numbers = [];
  for (let frame = 0; frame < frames; frame++) {
    plain.game.step(...inputs(frame));
    plain.game.confirm(plain.game.frames);
    if (plain.game.frames % EVERY === 0) {
      plain.seen.sums.push(plain.game.sum());
    }
  }
  for (const other of [1, 0]) {
    const side = await start({ ...options, careful: other === 1 });
    const guesses = new Guesses(side.game, inputs, { seed: 3 + other, other });
    for (let end = EVERY; end <= frames; end += EVERY) {
      guesses.play(end);
      side.seen.sums.push(side.game.sum());
      assert.equal(side.seen.sums.at(-1), plain.seen.sums[side.seen.sums.length - 1], `player ${2 - other}, frame ${end}`);
    }
    assert.deepEqual(side.result(), plain.result(), `player ${2 - other}`);
    numbers.push(guesses.wentBack);
  }
  return { ...plain, numbers };
}

for (const [name, frames, options] of [
  ['Exhibition', 4200, { mode: 'exhibition', seed: 8 }], ['Toy Field', 3400, { mode: 'toy-field' }],
  ['Challenge Mode', 3000, { mode: 'challenge', seed: 6 }], ['a minigame', 2600, { minigame: 3 }],
]) {
  test(`both players see the same: ${name}`, async () => {
    const { seen, numbers } = await compare(frames, match(frames, options), options);
    assert.ok(new Set(seen.sums).size > seen.sums.length * 0.9, 'something happens');
    assert.ok(Math.min(...numbers) > 50, `only went back ${numbers} times`);
  });
}

test('both players see the same: a save on the memory card', async () => {
  const next = random(5), other = Array.from({ length: 170 }, () => BigInt(Math.floor(next() * 4))); // left and right
  const held = (frame) => (frame % 1000 >= 200 && frame % 1000 < 204 ? START : frame >= 760 && frame < 764 ? START : frame >= 860 && frame % 45 < 4 ? A : 0);
  const { seen } = await compare(1700, (frame) => [BigInt(held(frame)), other[Math.floor(frame / 10)]], {});
  assert.ok(seen.saved);
});

test('both players restart in the same frame', async () => {
  const inputs = (frame) => {
    const state = frame % 900 >= 200 && frame % 900 < 204 ? START : frame >= 700 && frame < 760 ? B | X | START : 0;
    return [BigInt(state), BigInt(frame % 7 < 3 ? state | 1 : state)];
  };
  const log = [];
  const { game } = await compare(1400, inputs, { log: (text) => log.push(text) });
  assert.ok(game.restarted.until > 700 && game.restarted.until < 1000, `restarted at frame ${game.restarted.until}`);
  assert.ok(log.filter((line) => line.includes('Load dll. (0)')).length >= 6, 'every game started twice');
});

test('it does not matter when the disc answers', async () => {
  const frames = 2400, options = { mode: 'exhibition', seed: 1 }, inputs = match(frames, options), next = random(9);
  const run = async (delay) => {
    const { game, seen, result } = await start(options), questions = [];
    game.worker.postMessage = ({ id, request }) => {
      if (delay) {
        questions.push({ id, request, at: game.frames + delay() });
      }
    };
    for (let frame = 0; frame < frames; frame++) {
      game.step(...inputs(frame));
      game.confirm(game.frames);
      while (questions.length > 0 && questions[0].at <= game.frames) {
        const { id, request } = questions.shift();
        game.received({ id, bytes: game.disc.load(request) });
      }
      seen.sums.push(frame % EVERY ? 0 : game.sum());
    }
    return result();
  };
  const never = await run(); // then the game reads everything itself
  assert.deepEqual(await run(() => 0), never);
  assert.deepEqual(await run(() => Math.floor(next() * 12)), never);
});

test('drawing changes nothing, and it notices every change of what it draws', async () => {
  const frames = 2300, options = { contents: makeDisc(readTables(), { heavy: true }) }, press = presses(0, frames);
  const sides = await Promise.all([start(options), start(options)]);
  let missed = 0;
  sides[1].game.exports.gpu_check_writes(1);
  for (let frame = 0; frame < frames; frame++) {
    sides.forEach(({ game, seen }, i) => {
      game.step(...words(press[frame]), i === 1);
      game.confirm(game.frames);
      seen.sums.push(frame % EVERY ? 0 : game.sum());
    });
    missed += sides[1].game.exports.gpu_check_writes(1) !== 0;
  }
  assert.deepEqual(sides[1].result(), sides[0].result());
  assert.equal(missed, 0);
});

test('frames that run again are not drawn', async () => {
  const options = { mode: 'exhibition', seed: 8 }, inputs = match(3000, options), { game } = await start(options);
  const { renderer } = game, { play } = renderer;
  let pictures = 0, again = 0, widest = 0;
  renderer.play = (...recorded) => { pictures++; play.apply(renderer, recorded); };
  renderer.gl.viewport = (x, y, width) => { widest = Math.max(widest, width); };
  const run = (frames, draw) => {
    for (const end = game.frames + frames; game.frames < end;) {
      game.save();
      game.step(...inputs(game.frames), draw);
    }
  };
  for (let round = 0; round < 280; round++) {
    run(10, true);
    const before = pictures;
    game.load(game.frames - 3);
    run(3, false);
    game.confirm(game.frames);
    again += pictures - before;
  }
  assert.equal(pictures - again, 2800);
  assert.ok(again < 10, `${again} frames were drawn again`); // these make a copy that the game needs later

  // What the player chose stays, even if it was different in the older state.
  game.setScale(2);
  game.load(game.frames - 3);
  widest = 0;
  run(1, true);
  assert.equal(widest, 1280);
});

// Vectors do not calculate exactly on every processor. The functions there take care of that.
test('only port/src/host calculates with vectors', () => {
  const folder = new URL('../src/host/', import.meta.url);
  const code = readdirSync(folder).map((file) => readFileSync(new URL(file, folder), 'utf8')).join('\n');
  const isThere = (name) => name.startsWith('port_skin_') || new RegExp(`^\\S.*\\b${name}\\(.*\\{$`, 'm').test(code);
  const found = vectorCalculations(readFileSync(new URL('../../build/port/online.raw.wasm', import.meta.url)));
  assert.ok(found.has('port_concat') && found.has('port_reverb'));
  assert.deepEqual([...found].filter((name) => !isThere(name)), []);
});

test('every change of the memory has a mark', async () => {
  const frames = 3000;
  const demo = presses(0, frames);
  for (const [options, inputs] of [
    [{ mode: 'exhibition', seed: 1 }, match(frames, { mode: 'exhibition', seed: 1 })],
    [{ contents: makeDisc(readTables(), { heavy: true }) }, (frame) => words(demo[frame])],
  ]) {
    const { game } = await start(options);
    for (let frame = 0; frame < frames; frame++) {
      game.step(...inputs(frame));
      game.confirm(game.frames);
      if (frame % 10 === 0) {
        assert.equal(game.exports.state_unmarked(), 0, `frame ${frame}`);
      }
    }
    // The check itself works: change something behind the game's back.
    const place = addresses.g_GameLogic;
    game.save(); // so that no marks are left from the last frame
    game.memory.bytes[Memory.host(place, 1)] ^= 1;
    assert.notEqual(game.exports.state_unmarked(), 0);
    game.exports.port_touched(place, 1);
    assert.equal(game.exports.state_unmarked(), 0);
  }
});

test('processors may disagree about the sign of a number that does not exist', async () => {
  const { game } = await start({});
  const sum = (value) => {
    game.memory.put32(addresses.g_GameLogic, value);
    game.frames++; // so that it keeps another state
    return game.sum();
  };
  assert.equal(sum(0xFFC00000), sum(0x7FC00000)); // 0.0f / 0.0f
  assert.equal(sum(0xFFF80000), sum(0x7FF80000)); // the first half of 0.0 / 0.0
  assert.equal(new Set([0xFFC00000, 0xFFF80000, 0x7FC00001, 0xBF800000, 0x3F800000].map(sum)).size, 5);
});

test('it can go back eight frames and no further', async () => {
  const { game } = await start({});
  const sums = [];
  for (let frame = 0; frame < 400; frame++) {
    game.save();
    sums.push(game.sum());
    game.step(0n, 0n);
  }
  game.save();
  assert.throws(() => game.load(391), /cannot go back/);
  game.load(392);
  assert.equal(game.sum(), sums[392]);
  assert.ok(game.exports.memory.buffer.byteLength < 128 * 2 ** 20);
});

test('the page may change the memory between frames', async () => {
  const { game } = await start({}), memory = new ConsoleMemory(game), place = addresses.g_GameLogic;
  assert.equal(memory.getUint32(0), 0x47595145); // the disc's name
  assert.equal(memory.getUint16(0x80000004), 0x3031);
  memory.fill(7, place + 1, place + 3);
  assert.deepEqual([0, 1, 2, 3].map((i) => memory.getUint8(place + i)), [0, 7, 7, 0]);
  assert.equal(game.exports.state_unmarked(), 0);
  memory.fill(0, place + 1, place + 3);

  // Like the network code: save, step, take the sum, and sometimes go back.
  const PLACE = place + 0x3F0, inputs = (tick) => [BigInt(tick % 5), BigInt(tick % 7)];
  const core = timelineCore(game, (all) => all.setUint8(PLACE, all.getUint8(PLACE) * 5 + all.getUint8(PLACE + 1) + 1));
  const sums = [];
  const step = (tick, replaying) => {
    core.save(tick);
    core.step(tick, ...inputs(tick), replaying);
    sums[tick] ??= [];
    sums[tick].push(core.checksum(tick), memory.getUint8(PLACE));
  };
  for (let tick = 0; tick < 240; tick++) {
    step(tick, false);
    if (tick % 9 === 8) {
      core.load(tick - 5);
      for (let again = tick - 5; again <= tick; again++) {
        step(again, true);
      }
      core.confirm(tick - 7);
    }
  }
  for (const [sum, byte, ...later] of sums) {
    assert.ok(later.length === 0 || (later[0] === sum && later[1] === byte));
  }
  assert.ok(new Set(sums.map(([sum]) => sum)).size > 12);
  assert.equal(core.released(), 233 - 7); // the last time it went back
});

let server, browser;
before(async () => { [server, browser] = await Promise.all([serve(), openBrowser()]); });
after(async () => { await browser.close(); server.close(); });

test('the pictures are the same after going back', async () => {
  const frames = 2900, inputs = match(frames, { mode: 'exhibition', seed: 8 });
  const all = Array.from({ length: frames }, (_, frame) => inputs(frame).map(String));
  const stops = [1400, 1900, 2300, 2500, 2600, 2650, 2700, 2750, 2800, 2850, 2900];
  const [plain, guessed] = await Promise.all([[1, 0], [3, 7]].map(async ([draw, late]) => {
    const page = await browser.newPage();
    await page.goto(`${server.url}/port/tests/game.html?online&clock=8&draw=${draw}`);
    await page.waitForFunction(() => window.ready);
    await page.evaluate((tables) => window.start(tables), readTables());
    return page.evaluate((job) => window.play(...job), [stops, all, late]);
  }));
  stops.forEach((stop, i) => {
    assert.equal(guessed.seen[i].sum, plain.seen[i].sum, `frame ${stop}`);
    assert.ok(guessed.seen[i].picture === plain.seen[i].picture, `the picture of frame ${stop} is different`);
  });
  assert.ok(guessed.wentBack > 50 && plain.wentBack === 0, `went back ${guessed.wentBack} and ${plain.wentBack} times`);
});
