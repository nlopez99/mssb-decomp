// Plays every line of the main menu, every subject of Practice, all minigames and all stadiums with
// the made-up disc and scripted buttons, but without pictures. A test fails if the program stops with
// an error, or if the game does not get as far as it should.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';

import { HeadlessGame, addresses } from './headless.mjs';
import { crowd, presses } from './presses.mjs';

const module = new WebAssembly.Module(readFileSync(new URL('../../build/port/game.wasm', import.meta.url)));
const { g_d_GameSettings: settings, g_GameLogic: logic, g_Practice: practice, g_Minigame: minigames } = addresses;
const MODES = { 0: 'exhibition', 2: 'practice', 4: 'demo', 5: 'challenge', 6: 'toy-field', 7: 'minigames' };
const AT_BAT = 1, LIVE_BALL = 2, SECOND = 60;
const STADIUMS = ['Mario Stadium', 'Bowser\'s Castle', 'Wario Palace', 'Yoshi Park', 'Peach Garden', 'DK Jungle'];
const SUBJECTS = ['pitching', 'batting', 'fielding', 'baserunning', 'free play'];

// How many people play.
function people(memory, mode) {
  if (mode !== 'minigames' && mode !== 'toy-field') {
    return memory.u8(settings + 0x10) + 1;
  }
  const NOBODY = 0xFF, player = (i) => memory.u8(minigames + 0x18CC + i) !== NOBODY && !memory.u8(minigames + 0x18D8 + i);
  return [0, 1, 2, 3].filter(player).length;
}

// Plays one game and counts for how many frames `expected` describes what the player sees.
async function reaches(expected, { frames, seed = 0, players, ...options }) {
  const game = new HeadlessGame(module, { seed, ...options }), counts = expected.map(() => 0);
  let press = presses(seed, frames, options);
  if (players) {
    press = crowd(press, frames, { seed, players, mode: options.mode });
  }
  await game.start();
  const { memory } = game, seen = {};
  for (let frame = 0; frame < frames; frame++) {
    game.play(press[frame] ?? 0);
    const mode = MODES[memory.u8(settings + 7)], now = memory.u8(settings + 6) !== 2 ? { mode: 'menu' } : {
      mode, stadium: memory.u8(settings + 9), status: memory.u8(logic + 0x11E), subject: memory.u8(practice + 0x199), people: people(memory, mode),
    };
    expected.forEach((what, i) => { counts[i] += Object.entries(what).every(([key, value]) => now[key] === value); });
    const place = Object.values(now).join(' ');
    seen[place] = (seen[place] ?? 0) + 1;
  }
  assert.equal(game.restartCode, undefined);
  const all = Object.entries(seen).map(([place, count]) => `${count} ${place}`).join(', ');
  expected.forEach((what, i) => {
    assert.ok(counts[i] >= SECOND, `${Object.values(what).join(' ')} for only ${counts[i]} frames. All frames: ${all}`);
  });
}

STADIUMS.forEach((name, stadium) => test(`the title's match in stadium ${stadium}, ${name}`, () => reaches([
  { mode: 'demo', stadium, status: AT_BAT }, { mode: 'demo', stadium, status: LIVE_BALL },
], { stadium, frames: 3300 })));

test('Exhibition: teams, line-ups and a match', () => reaches([
  { mode: 'exhibition', status: AT_BAT }, { mode: 'exhibition', status: LIVE_BALL },
], { mode: 'exhibition', seed: 1, frames: 5000 }));

test('Challenge Mode: into the first match', () => reaches([
  { mode: 'challenge', status: AT_BAT },
], { mode: 'challenge', seed: 6, frames: 5000 }));

test('Toy Field', () => reaches([
  { mode: 'toy-field', stadium: 6, status: AT_BAT }, { mode: 'toy-field', stadium: 6, status: LIVE_BALL },
], { mode: 'toy-field', seed: 1, frames: 5000 }));

SUBJECTS.forEach((name, subject) => test(`Practice: ${name}`, () => reaches([
  { mode: 'practice', subject, status: subject === 3 ? LIVE_BALL : AT_BAT },
], { mode: 'practice', subject, seed: 2, frames: 3000 })));

for (let minigame = 1; minigame <= 7; minigame++) {
  test(`minigame ${minigame}`, () => reaches([
    { mode: 'minigames', status: minigame <= 3 ? AT_BAT : LIVE_BALL },
  ], { minigame, frames: 3600 }));
}

// These use the sticks and triggers, too.
for (const [name, players, seed] of [['one player', 1, 1], ['two players', 2, 8]]) {
  test(`Exhibition with ${name}`, () => reaches([
    { mode: 'exhibition', status: AT_BAT, people: players }, { mode: 'exhibition', status: LIVE_BALL, people: players },
  ], { mode: 'exhibition', seed, players, frames: 6000 }));
}

test('Toy Field with four players', () => reaches([
  { mode: 'toy-field', status: AT_BAT, people: 4 },
], { mode: 'toy-field', seed: 1, players: 4, frames: 4500 }));

for (let minigame = 1; minigame <= 7; minigame++) {
  test(`minigame ${minigame} with four players`, () => reaches([
    { mode: 'minigames', status: minigame <= 3 || minigame === 7 ? AT_BAT : LIVE_BALL, people: 4 },
  ], { minigame, seed: 1, players: 4, frames: 4500 }));
}
