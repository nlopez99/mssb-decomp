// What reaches the speakers: tones from the game's mixer at 32 kHz, and streamed music at 48 kHz.
import assert from 'node:assert/strict';
import test from 'node:test';

import { start } from './module.mjs';

const RATE = 48000;

// Runs a function of sound.guest.c several times. Returns both sides of what comes out.
function record(game, times, call) {
  const sides = [[], []];
  for (let i = 0; i < times; i++) {
    call(i);
    const count = game.exports.audio_take(), at = game.exports.audio_buffer() >> 1;
    const made = new Int16Array(game.exports.memory.buffer).subarray(at, at + count * 2);
    made.forEach((value, n) => sides[n & 1].push(value));
  }
  return sides;
}

// How loud the tone of this frequency is in the samples, and how loud everything else.
function analyse(samples, frequency) {
  const part = samples.slice(2400, 2400 + RATE / 10); // whole waves of 10 Hz and its multiples
  let sine = 0, cosine = 0;
  part.forEach((value, i) => {
    sine += value * Math.sin(2 * Math.PI * frequency * i / RATE);
    cosine += value * Math.cos(2 * Math.PI * frequency * i / RATE);
  });
  sine *= 2 / part.length;
  cosine *= 2 / part.length;
  const rest = part.reduce((sum, value, i) => {
    const wave = sine * Math.sin(2 * Math.PI * frequency * i / RATE) + cosine * Math.cos(2 * Math.PI * frequency * i / RATE);
    return sum + (value - wave) ** 2;
  }, 0);
  return { loudness: Math.hypot(sine, cosine), rest: Math.sqrt(2 * rest / part.length) };
}

for (const frequency of [100, 1000, 5000, 9000, 11000]) {
  test(`a tone of ${frequency} Hz keeps its pitch and loudness`, (t) => {
    const game = start(), [left, right] = record(game, 40, (i) => game.exports.sound_tone(frequency, 20000, i * 160));
    assert.equal(left.length, 40 * 240);
    const { loudness, rest } = analyse(left, frequency);
    t.diagnostic(`loudness ${(loudness / 20000).toFixed(4)}, the rest ${(20 * Math.log10(rest / 20000)).toFixed(1)} dB`);
    assert.ok(loudness > 0.97 * 20000 && loudness < 1.02 * 20000, `loudness ${loudness}`);
    assert.ok(rest < 20000 / 300, `noise ${rest}`);
    assert.ok(right.every((value) => value === 0));
  });
}

// Compresses music like the discs of the console: blocks of 32 bytes with 28 samples per side.
const FIRST = [0, 0x3C, 0x73, 0x62], SECOND = [0, 0, -0x34, -0x37];
function compress(sides) {
  const blocks = Math.ceil(sides[0].length / 28), bytes = new Uint8Array(blocks * 32);
  sides.forEach((samples, side) => {
    let past = [0, 0];
    for (let block = 0; block < blocks; block++) {
      let best = { error: Infinity };
      for (let kind = 0; kind < 4; kind++) {
        for (let shift = 0; shift <= 12; shift++) {
          let [one, two] = past, error = 0;
          const codes = [];
          for (let i = 0; i < 28; i++) {
            const wanted = (samples[block * 28 + i] ?? 0) * 64, guess = FIRST[kind] * one + SECOND[kind] * two + 0x20 >> 6;
            const code = Math.max(-8, Math.min(7, Math.round((wanted - guess) / 64 / (4096 >> shift))));
            [one, two] = [(code * 4096 >> shift) * 64 + guess, one];
            codes.push(code & 15);
            error += (one - wanted) ** 2;
          }
          if (error < best.error) {
            best = { error, header: kind << 4 | shift, codes, past: [one, two] };
          }
        }
      }
      past = best.past;
      bytes[block * 32 + side] = bytes[block * 32 + side + 2] = best.header;
      best.codes.forEach((code, i) => { bytes[block * 32 + 4 + i] |= code << side * 4; });
    }
  });
  return bytes;
}

const tone = (frequency, loudness, count) =>
  Array.from({ length: count }, (_, i) => Math.round(Math.sin(2 * Math.PI * frequency * i / RATE) * loudness));

// `late` tells how many blocks of 5 ms a read takes, from how many frames it may take.
function music(file, { late = () => 0, volumes = [255, 255] } = {}) {
  const waiting = [], reads = [], allowed = [];
  const { exports, messages } = start({
    stream_read: (serial, offset, length, to, frames) => {
      reads.push([offset, length]);
      allowed.push(frames);
      waiting.push({ left: late(frames), serial, bytes: file.subarray(offset - 0x8000, offset - 0x8000 + length), to });
    },
  });
  exports.sound_music(0x8000, file.length, ...volumes);
  const frame = () => {
    for (const read of waiting.splice(0)) {
      if (read.left-- > 0) {
        waiting.push(read);
      } else {
        new Uint8Array(exports.memory.buffer).set(read.bytes, read.to);
        exports.stream_data(read.serial);
      }
    }
    exports.sound_nothing();
  };
  return { game: { exports }, frame, reads, allowed, messages: () => messages };
}

test('music is decompressed, and each side has its volume', (t) => {
  const file = compress([tone(1000, 12000, RATE / 2), tone(300, 9000, RATE / 2)]);
  const { game, frame, reads } = music(file, { volumes: [255, 127] });
  const [left, right] = record(game, 90, frame), one = analyse(left, 1000), other = analyse(right, 300);
  t.diagnostic(`noise ${(20 * Math.log10(one.rest / 12000)).toFixed(1)} and ${(20 * Math.log10(other.rest / 4500)).toFixed(1)} dB`);
  assert.ok(Math.abs(one.loudness - 12000) < 50, `left ${one.loudness}`);
  assert.ok(Math.abs(other.loudness - 9000 * 127 / 256) < 50, `right ${other.loudness}`);
  assert.ok(one.rest < 120 && other.rest < 60, `noise ${one.rest} and ${other.rest}`);
  assert.deepEqual(reads[0], [0x8000, Math.min(file.length, 0x4000)]);
  assert.ok(reads.every(([offset], i) => offset === 0x8000 + i * 0x4000), 'reads the file once, from the start to the end');
});

test('music ends with its file', () => {
  const file = compress([tone(1000, 12000, RATE / 10), tone(300, 9000, RATE / 10)]);
  const { game, frame, messages } = music(file), [left] = record(game, 15, frame);
  game.exports.sound_music_finished(0);
  assert.ok(Math.max(...left.slice(-240)) > 10000);
  const [rest] = record(game, 15, frame);
  game.exports.sound_music_finished(1);
  assert.deepEqual(messages(), []);
  assert.ok(rest.slice(-240).every((value) => value === 0));
});

test('music goes on after a slow read, without a jump', () => {
  const file = compress([tone(1000, 12000, RATE * 2), tone(300, 9000, RATE * 2)]);
  const { game, frame } = music(file, { late: () => 30 }), [left] = record(game, 390, frame);
  const heard = left.filter((value, i) => value || left[i - 1] || left[i + 1]);
  // Nothing is lost: what comes out is the whole wave, with pauses in between.
  assert.ok(heard.length > RATE * 1.4, `${heard.length} samples`);
  const wave = tone(1000, 12000, heard.length + 2);
  const start = heard.findIndex((value) => Math.abs(value) > 0);
  const far = heard.slice(start, start + 5000).filter((value, i) => Math.abs(value - wave[i + 1]) > 400).length;
  assert.ok(far < 10, `${far} samples are far from the wave`);
});

// Online play uses all the time that a read may take, but at least three frames of 3 1/3 blocks.
test('music does not stop if every read takes as long as it may', () => {
  const file = compress([tone(1000, 12000, RATE * 3.2), tone(300, 9000, RATE * 3.2)]);
  const { game, frame, allowed } = music(file, { late: (frames) => Math.ceil(Math.max(frames, 3) * 10 / 3) - 1 });
  const [left] = record(game, 640, frame), start = left.findIndex((value) => value !== 0);
  for (let at = start; at < start + RATE * 2.8; at += RATE / 10) {
    const { loudness, rest } = analyse(left.slice(at), 1000);
    assert.ok(Math.abs(loudness - 12000) < 50 && rest < 120, `loudness ${loudness}, noise ${rest} after ${at} samples`);
  }
  assert.ok(allowed.length > 9 && allowed.slice(4).every((frames) => frames >= 15), `may take ${allowed} frames`);
});
