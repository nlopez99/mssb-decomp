// The page's timing on different displays and devices, with a made-up clock.
import assert from 'node:assert/strict';
import test from 'node:test';

import { FRAME, Pacer, Quality, SCALES } from '../web/pace.js';

let seed = 1;
const random = () => (seed = seed * 48271 % 2147483647) / 2147483647;

// Shows pictures for some seconds. Returns how many of the game's frames ran before each one.
function show({ interval, seconds = 10, jitter = 1, pacer = new Pacer() }) {
  const counts = [];
  for (let time = 0; time < seconds * 1000; time += interval) {
    counts.push(pacer.frames(5000 + time + (random() - 0.5) * jitter));
  }
  return counts;
}
const sum = (counts) => counts.reduce((total, one) => total + one, 0);

test('a display with 60 pictures per second shows every frame once', () => {
  for (const rate of [59.94, 60, 60.2]) {
    assert.ok(show({ interval: 1000 / rate, jitter: 4 }).slice(20).every((count) => count === 1), `${rate} Hz`);
  }
});

test('a display with 120 pictures per second shows every frame twice', () => {
  const counts = show({ interval: 1000 / 120, jitter: 2 }).slice(40);
  assert.ok(counts.every((count, i) => count === (i % 2 ? 1 - counts[0] : counts[0])));
});

test('the game keeps its speed on other displays', () => {
  for (const rate of [48, 50, 75, 90, 100, 144, 165, 240]) {
    const frames = sum(show({ interval: 1000 / rate, seconds: 20 }));
    assert.ok(Math.abs(frames / 20 / 59.94 - 1) < 0.015, `${frames / 20} frames per second at ${rate} Hz`);
  }
});

test('slow devices skip pictures, not frames', () => {
  for (const pictures of [15, 20, 30, 40]) {
    const counts = show({ interval: 1000 / pictures, seconds: 20 });
    assert.ok(Math.abs(sum(counts) / 20 / 59.94 - 1) < 0.015, `${sum(counts) / 20} frames per second with ${pictures} pictures`);
  }
});

test('one late picture does not change the speed', () => {
  const pacer = new Pacer();
  let time = 0, frames = 0;
  for (let i = 0; i < 1200; i++) {
    frames += pacer.frames(time);
    time += i % 100 === 50 ? 50 : 1000 / 60;
  }
  assert.ok(Math.abs(frames / (time / FRAME) - 1) < 0.01, `${frames} of ${time / FRAME} frames`);
});

test('very slow devices play in slow motion', () => {
  assert.ok(show({ interval: 200 }).every((count) => count <= 4));
});

test('the game does not catch up after a pause', () => {
  const pacer = new Pacer();
  show({ interval: 1000 / 60, pacer });
  assert.equal(pacer.frames(60000), 1);
  assert.equal(pacer.frames(60000 + 1000 / 60), 1);
});

// A device whose graphics processor needs `pixels` milliseconds for a picture at scale 1, on a
// display with 60 pictures per second or `most`.
function play({ scale, pixels, busy = 4, most = 60, seconds = 60 }) {
  const quality = new Quality(scale), used = [];
  for (let time = 0; time < seconds * 1000;) {
    const needed = Math.max(busy, pixels * quality.scale ** 2), interval = Math.ceil(needed / (1000 / most) - 0.01) * 1000 / most;
    time += interval;
    const next = quality.observe(interval, busy);
    if (next !== used.at(-1)) {
      used.push(next);
    }
  }
  return used;
}

test('a fast device keeps its resolution', () => {
  assert.deepEqual(play({ scale: 3, pixels: 1 }), [3]);
});

test('the resolution goes down until pictures are in time', () => {
  const used = play({ scale: 3, pixels: 9 });
  assert.deepEqual(used, [3, 2, 1.5, 1]);
  assert.equal(play({ scale: 1, pixels: 60 }).at(-1), 0.5);
});

test('a slow processor does not cost resolution', () => {
  assert.deepEqual(play({ scale: 2, pixels: 1, busy: 30 }), [2]);
});

test('a display with 30 pictures per second does not cost resolution', () => {
  const used = play({ scale: 2, pixels: 1, most: 30 });
  assert.equal(used.at(-1), 2);
  assert.ok(used.length <= 4, `${used}`);
});

test('scales are in order', () => {
  assert.deepEqual(SCALES, [...SCALES].sort((a, b) => a - b));
});
