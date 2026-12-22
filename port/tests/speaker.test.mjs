// The sound player that runs in the browser's audio thread, with a made-up sound card.
import assert from 'node:assert/strict';
import test from 'node:test';

let Speaker;
globalThis.AudioWorkletProcessor = class { port = {}; };
globalThis.registerProcessor = (name, made) => { Speaker = made; };
await import('../web/audio-worklet.js');

const PIECE = 128; // samples that the sound card asks for at a time

// Plays a tone of 480 Hz. `drift` is how much faster the game runs than the sound card says,
// `pause(time)` tells whether the game is stuck then, `hiccup` delays some of the frames.
function play({ rate = 48000, seconds = 10, drift = 1, pause = () => false, hiccup = 0 }) {
  globalThis.sampleRate = rate;
  const speaker = new Speaker(), source = {}, heard = [[], []], reserves = [];
  speaker.port.onmessage({ data: source });
  let sent = 0, due = 0, waiting = 0;
  for (let time = 0; time < seconds; time += PIECE / rate) {
    waiting = Math.max(0, waiting - PIECE / rate);
    if (!pause(time)) {
      due += PIECE / rate * 59.94 * drift;
    }
    if (hiccup && Math.random() < 0.002) {
      waiting = hiccup;
    }
    while (due >= 1 && !waiting) {
      due--;
      const samples = new Int16Array(801 * 2);
      for (let i = 0; i < 801; i++, sent++) {
        samples[i * 2] = Math.sin(2 * Math.PI * 480 * sent / 48000) * 16384;
        samples[i * 2 + 1] = -samples[i * 2];
      }
      source.onmessage({ data: samples });
    }
    const output = [new Float32Array(PIECE), new Float32Array(PIECE)];
    assert.equal(speaker.process([], [output]), true);
    output.forEach((side, i) => heard[i].push(...side));
    reserves.push(speaker.end - speaker.at);
  }
  return { left: heard[0], right: heard[1], reserves, speaker, sent };
}

// Between neighbouring samples of the tone. Larger steps are heard as clicks.
const STEP = 0.5 * 2 * Math.PI * 480;
function checkSmooth({ left }, rate, from = 0) {
  for (let i = from + 1; i < left.length; i++) {
    assert.ok(Math.abs(left[i] - left[i - 1]) < STEP / rate * 1.05, `a click after ${(i / rate).toFixed(2)} s`);
  }
}

function pitch(samples, rate) {
  let first, last, waves = 0;
  for (let i = 1; i < samples.length; i++) {
    if (samples[i - 1] < 0 && samples[i] >= 0) {
      const at = i - samples[i] / (samples[i] - samples[i - 1]);
      first ??= at;
      last = at;
      waves++;
    }
  }
  return (waves - 1) / (last - first) * rate;
}

for (const rate of [48000, 44100, 96000]) {
  for (const drift of [0.997, 1, 1.003]) {
    test(`a sound card with ${rate} Hz, the game at ${(drift * 100).toFixed(1)}%`, () => {
      const result = play({ rate, drift, seconds: 20 }), { left, right, reserves } = result;
      checkSmooth(result, rate);
      const second = left.slice(-rate), tone = pitch(second, rate);
      assert.ok(Math.abs(tone / 480 / drift - 1) < 0.004, `${tone} Hz`);
      assert.ok(second.every((value, i) => Math.abs(value + right[right.length - rate + i]) < 1e-6), 'both sides');
      const later = reserves.slice(reserves.length >> 1), most = Math.max(...later);
      assert.ok(Math.min(...later) > 500 && most < 5000, `reserve ${Math.min(...later)} to ${most}`);
    });
  }
}

test('a pause fades out, and sound comes back without a click', () => {
  const result = play({ pause: (time) => time > 3 && time < 5 });
  checkSmooth(result, 48000);
  assert.ok(result.left.slice(48000 * 4, 48000 * 4.5).every((value) => value === 0));
  assert.ok(Math.max(...result.left.slice(-1000)) > 0.45);
});

test('a device that often stops gets a larger reserve', () => {
  const calm = play({ seconds: 30 }), rough = play({ seconds: 30, hiccup: 0.08 });
  assert.equal(calm.speaker.wanted, 2000);
  assert.ok(rough.speaker.wanted > 2000 && rough.speaker.wanted <= 8000, `${rough.speaker.wanted}`);
});

test('sound from the past is dropped', () => {
  const { speaker } = play({ seconds: 1 });
  for (let i = 0; i < 10; i++) {
    speaker.receive(new Int16Array(3200 * 2));
    assert.ok(speaker.end - speaker.at < speaker.wanted * 3 + 3200);
  }
});
