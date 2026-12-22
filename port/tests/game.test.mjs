// Plays the game itself in a browser, with the made-up disc of fake-disc.js: from the start to the
// menus, and the match between computer players that the title shows after a while.
import assert from 'node:assert/strict';
import test from 'node:test';

import { available, openBrowser, serve } from './browser.mjs';
import { TITLE } from './fake-sounds.js';
import { presses } from './presses.mjs';
import { readAddresses, readTables } from './tables.mjs';

const A = 0x100, B = 0x200, X = 0x400, START = 0x1000;

// Presses buttons for a moment: hold({ frame: buttons }).
const hold = (presses, length = 4) => Object.fromEntries(Object.entries(presses).flatMap(([frame, buttons]) =>
  Array.from({ length }, (_, i) => [Number(frame) + i, buttons])));

const bright = (color) => Math.max(...color) > 60;

// How loud a tone is in the samples.
function loudness(samples, frequency) {
  let sine = 0, cosine = 0;
  samples.forEach((value, i) => {
    sine += value * Math.sin(2 * Math.PI * frequency * i / 48000);
    cosine += value * Math.cos(2 * Math.PI * frequency * i / 48000);
  });
  return Math.hypot(sine, cosine) * 2 / samples.length;
}

test('the game', { skip: available ? false : 'Playwright is not installed', concurrency: true }, async (t) => {
  const tables = readTables(), addresses = readAddresses();
  const [server, browser] = await Promise.all([serve(), openBrowser()]);
  t.after(async () => {
    await browser.close();
    server.close();
  });

  // Starts the game. Returns a function that runs it up to a frame.
  const start = async (parameters = '') => {
    const page = await browser.newPage(), problems = [];
    page.on('pageerror', (error) => problems.push(error.message));
    await page.goto(`${server.url}/port/tests/game.html${parameters}`);
    await page.waitForFunction(() => window.ready, null, { timeout: 30000 })
      .catch((error) => assert.fail([...problems, error.message].join('\n')));
    await page.evaluate((tables) => window.start(tables), tables);
    let last;
    const run = async (end, press, watch) => {
      last = await page.evaluate((values) => window.run(...values), [end, press, watch]);
      assert.equal(last.error, undefined, `frame ${last.frame}`);
      return last;
    };
    // The colors in a row of the last picture, from left to right.
    const row = (y, x = 170, end = 480) => page.evaluate(async ([picture, y, x, end]) => {
      const image = new Image();
      image.src = picture;
      await image.decode();
      const context = new OffscreenCanvas(640, 448).getContext('2d'), colors = [];
      context.drawImage(image, 0, 0, 640, 448);
      for (; x < end; x += 10) {
        colors.push([...context.getImageData(x, y, 1, 1).data.slice(0, 3)]);
      }
      return colors;
    }, [last.picture, y, x, end]);
    return { page, run, row };
  };

  const menus = t.test('from the start to the menus', async () => {
    const { page, run, row } = await start();
    const { log } = await run(190);
    assert.ok(log.some((line) => line.includes('Load dll. (0)')), 'loads the program of the menus');
    assert.ok((await row(200)).every(bright), 'the health warning');
    const press = hold({ 200: START, 850: START });
    for (const frame of [300, 420, 540]) {
      await run(frame, press);
      assert.ok((await row(224)).some(bright), `the logo in frame ${frame}`);
    }
    // The movie has bars from brown to light blue that move to the left.
    await run(640, press);
    const bars = await row(224);
    assert.ok(bars.some(([r, , b]) => r > b + 60) && bars.some(([r, , b]) => b > r + 60), bars.join(' '));
    await run(660, press);
    assert.notDeepEqual(await row(224), bars, 'the movie moves');
    // The title has its own sound and waits for a button.
    await run(840, press);
    const heard = await page.evaluate(() => window.heard()), tone = loudness(heard, TITLE.frequency);
    assert.ok(tone > 3000, `the title's tone has loudness ${tone}`);
    const others = [100, 200, 300, 500, 600, 800, 1200].map((frequency) => loudness(heard, frequency));
    assert.ok(others.every((one) => one < tone / 20), `${tone} and ${others}`);
    const before = await run(849, press), after = await run(1000, press);
    assert.notEqual(before.picture, after.picture);
    assert.ok(loudness((await page.evaluate(() => window.heard())).slice(-9600), TITLE.frequency) < tone / 50, 'the title is over');
  });

  // Computer players have a match when nobody presses a button at the title.
  const MATCH = 1345, END = 4200;
  const skip = hold(Object.fromEntries(Array.from({ length: 11 }, (_, i) => [200 + i * 60, i % 2 ? A : START])));
  const watch = [['u8', addresses.g_GameLogic + 0x11E], ['u8', addresses.g_Pitcher + 0x13E], ['f32', addresses.g_Ball + 4], ['f32', addresses.g_Ball + 8]];
  const AT_BAT = 1, LIVE_BALL = 2, WINDUP = 2, IN_AIR = 3;
  const states = {};

  const match = t.test('a match', async (t) => {
    const { page, run, row } = await start('?draw=16');
    const { log } = await run(MATCH + 1, skip);
    assert.ok(log.some((line) => line.includes('Load dll. (1)')), 'loads the program of matches');
    await run(1900, skip);
    const field = await row(250, 20, 620);
    assert.ok(field.filter(([, g, b]) => g > b + 100).length > field.length / 2, `the field is ${field.join(' ')}`);
    const watched = [];
    for (const frame of [2300, END]) {
      watched.push(...(await run(frame, skip, watch)).watched);
      states[frame] = await page.evaluate(() => window.state());
    }
    const pitches = watched.flatMap(([, pitcher], i) => (i && pitcher === IN_AIR && watched[i - 1][1] === WINDUP ? [i] : []));
    const hits = watched.flatMap(([game], i) => (i && game === LIVE_BALL && watched[i - 1][0] === AT_BAT ? [i] : []));
    t.diagnostic(`${pitches.length} pitches, ${hits.length} hits`);
    assert.ok(pitches.length >= 3);
    for (const pitch of pitches) {
      const flight = watched.slice(pitch, pitch + 120).findIndex(([, , , distance]) => distance < 1.5);
      assert.ok(watched[pitch][3] > 15 && flight > 15 && flight < 119, `from ${watched[pitch][3]} m to the batter in ${flight} frames`);
    }
    assert.ok(hits.length >= 1);
    let bounces = 0;
    for (const hit of hits) {
      const flight = watched.slice(hit, hit + 300).filter(([game]) => game === LIVE_BALL), heights = flight.map(([, , height]) => height);
      assert.ok(Math.max(...flight.map(([, , , distance]) => distance)) > 10, 'the ball leaves the infield');
      assert.ok(heights.every((height) => height > -0.5 && height < 100), 'and comes down');
      bounces += heights.filter((height, i) => i && height < 0.5 && height < heights[i - 1] && height < heights[i + 1]).length;
    }
    assert.ok(bounces >= 1, 'a ball bounces off the ground');
  });

  // On slow devices the page draws only some of the frames. The game must not notice.
  const complete = t.test('the match with every picture', async () => {
    const { page, run } = await start();
    await run(2300, skip);
    states.complete = await page.evaluate(() => window.state());
  });

  // Through the menus and the choice of a character.
  const minigame = t.test('a minigame', async () => {
    const { run, row } = await start('?draw=16');
    const watch = [['u8', addresses.g_d_GameSettings + 7], ['u8', addresses.g_Minigame + 0x1A2A], ['u8', addresses.g_GameLogic + 0x11E]];
    const MINIGAMES = 7, BOB_OMB_DERBY = 1;
    const { watched } = await run(3000, presses(0, 3000, { minigame: BOB_OMB_DERBY }), watch);
    const played = watched.filter(([mode, number, status]) => mode === MINIGAMES && number === BOB_OMB_DERBY && status === AT_BAT);
    assert.ok(played.length > 400, `it goes on for ${played.length} frames`);
    const head = await row(297, 460, 560);
    assert.ok(head.some(([r, g, b]) => g > r + 60 && b > r + 60), `the batter's head is somewhere in ${head.join(' ')}`);
  });

  // From the map to a castle, and after choosing a team and its positions into the match there.
  const challenge = t.test('Challenge Mode', async () => {
    const CLOCK = 6; // with these random numbers, the buttons get there early
    const { run } = await start(`?draw=16&clock=${CLOCK}`);
    const settings = addresses.g_d_GameSettings, GAME = 2, CHALLENGE = 5, MAP = 16, TEAM = 10, POSITIONS = 11;
    const watch = [['u8', settings + 6], ['u8', settings + 7], ['u8', addresses.lbl_800E877C + 3], ['u8', addresses.g_GameLogic + 0x11E]];
    const { watched } = await run(4900, presses(CLOCK, 4900, { mode: 'challenge' }), watch);
    const frames = watched.filter(([, mode]) => mode === CHALLENGE), screens = new Set(frames.map(([, , screen]) => screen));
    assert.ok([MAP, TEAM, POSITIONS].every((screen) => screens.has(screen)), `screens ${[...screens]}`);
    const played = frames.filter(([program, , , status]) => program === GAME && status === AT_BAT);
    assert.ok(played.length > 100, `the match goes on for ${played.length} frames`);
  });

  const reset = t.test('back to the start', async () => {
    const { run } = await start('?draw=16');
    const { log } = await run(1100, { ...hold({ 200: START }), ...hold({ 800: B | X | START }, 60) });
    assert.ok(log.some((line) => line.includes('restarts')), log.join('\n'));
    assert.equal(log.filter((line) => line.includes('Load dll. (0)')).length, 2);
  });

  const saving = t.test('a save on a new memory card', async () => {
    const { page, run } = await start('?draw=30');
    const message = [['u8', addresses.lbl_803C50E8 + 0x3F]], ASK = 11, SAVE = 12, LOAD = 16;
    // From the start past the title, and then A for every question. Returns the messages that the
    // game shows about the memory card.
    const answer = async (first) => {
      const presses = { [first + 200]: START, [first + 760]: START };
      for (let frame = first + 860; frame < first + 1300; frame += 45) {
        presses[frame] = A;
      }
      await run(first + 850, hold(presses));
      const { watched } = await run(first + 1300, hold(presses), message);
      return new Set(watched.flat());
    };
    const before = await answer(0);
    assert.ok(before.has(ASK) && before.has(SAVE) && !before.has(LOAD), `messages ${[...before]}`);
    const owner = await page.evaluate(() => String.fromCharCode(...window.card.slice(0x2000, 0x2006), ...window.card.slice(0x2008, 0x2015)));
    assert.equal(owner, 'GYQE01MarioBaseball');
    await page.evaluate(() => window.game.start());
    const after = await answer(1300);
    assert.ok(after.has(LOAD) && !after.has(ASK) && !after.has(SAVE), `messages ${[...after]}`);
  });

  await Promise.all([menus, match, complete, minigame, challenge, reset, saving]);
  assert.equal(states.complete, states[2300], 'the game is the same with and without skipped pictures');
});
