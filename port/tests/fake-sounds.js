// Sounds for the made-up disc, in the format of the console's sound library MusyX, see
// include/musyx/musyx_priv.h. Every effect of the game is a short beep, except for the one that
// the title waits for.
import { Data, align, join } from './fake-data.js';

export const RATE = 32000, TITLE = { effect: 0x318, frequency: 400, seconds: 10 };

const sine = (frequency, seconds, loudness) =>
  Array.from({ length: RATE * seconds }, (_, i) => Math.round(Math.sin(2 * Math.PI * frequency * i / RATE) * loudness));

// Compresses samples like the console's: 8 bytes hold a predictor, a shift and 14 differences.
const PREDICTORS = [[0, 0], [2048, 0], [4096, -2048], [3600, -1700], [0, 0], [0, 0], [0, 0], [0, 0]];
export function compress(samples) {
  const bytes = new Uint8Array(Math.ceil(samples.length / 14) * 8);
  let past = [0, 0];
  for (let block = 0; block < bytes.length / 8; block++) {
    let best = { error: Infinity };
    for (let predictor = 0; predictor < 4; predictor++) {
      for (let shift = 0; shift < 12; shift++) {
        const [a, b] = PREDICTORS[predictor], codes = [];
        let [one, two] = past, error = 0;
        for (let i = 0; i < 14; i++) {
          const wanted = samples[block * 14 + i] ?? 0, guess = a * one + b * two + 1024;
          const code = Math.max(-8, Math.min(7, Math.round((wanted - guess / 2048) / (1 << shift))));
          const got = Math.max(-32768, Math.min(32767, (code << shift + 11) + guess >> 11));
          codes.push(code & 15);
          error += (got - wanted) ** 2;
          [one, two] = [got, one];
        }
        if (error < best.error) {
          best = { error, header: predictor << 4 | shift, codes, past: [one, two] };
        }
      }
    }
    past = best.past;
    bytes[block * 8] = best.header;
    for (let i = 0; i < 14; i += 2) {
      bytes[block * 8 + 1 + i / 2] = best.codes[i] << 4 | best.codes[i + 1];
    }
  }
  return bytes;
}

// The small programs that play effects.
const START_SAMPLE = 0x10, WAIT = 0x107, STOP_SAMPLE = 0x11; // a wait ends when the effect is stopped
const macro = (sample, seconds) => [[sample << 8 | START_SAMPLE, 0], [WAIT, seconds * 1000 << 16], [STOP_SAMPLE, 0], [0, 0]];

// A list of parts, each with its distance to the next one and its number.
function pool(parts) {
  const all = parts.map((steps, i) => new Data(8 + steps.length * 8).u32(0, 8 + steps.length * 8).u16(4, i + 1).u32(8, ...steps.flat()));
  return [...all, new Data(8).u32(0, 0xFFFFFFFF)].map((part) => part.bytes);
}

// A file with groups of every number. `withEffects` is the group that has all effects, if any.
export function sounds(withEffects) {
  const GROUPS = 256, SIZE = 0x28, EFFECTS = 0x400, last = GROUPS * SIZE, nothing = last + SIZE, lists = nothing + 8;
  const project = new Data(withEffects === undefined ? lists : lists + 0x14 + EFFECTS * 10);
  for (let group = 0; group < GROUPS; group++) {
    project.u32(group * SIZE, (group + 1) * SIZE).u16(group * SIZE + 4, group, 1);
    project.u32(group * SIZE + 8, nothing, nothing, nothing, nothing, nothing, nothing + 4);
  }
  project.u32(last, 0xFFFFFFFF).u16(nothing, 0xFFFF);
  const samples = [sine(800, 0.1, 6000), sine(TITLE.frequency, 0.25, 9000)], data = samples.map(compress);
  if (withEffects !== undefined) {
    project.u32(withEffects * SIZE + 8, lists, lists).u32(withEffects * SIZE + 0x1C, lists + 0x10);
    project.u16(lists, 1, 2, 0xFFFF).u16(lists + 0x10, EFFECTS);
    for (let effect = 0; effect < EFFECTS; effect++) {
      const at = lists + 0x14 + effect * 10, title = effect === TITLE.effect;
      project.u16(at, effect, title ? 2 : 1).u8(at + 4, 4, 64, 127, 64, title ? 60 : 54 + effect % 12, 31);
    }
  }
  const macros = pool([macro(1, 0.2), macro(2, TITLE.seconds)]);
  const start = 0x10, end = start + macros.reduce((sum, part) => sum + part.length, 0) - 8;
  const programs = join(new Data(0x10).u32(0, start, end, end, end).bytes, ...macros);
  // Where the samples are, and how to decompress them. The second one repeats.
  const list = new Data(3 * 0x20 + 2 * 0x28);
  samples.forEach((sample, i) => {
    const at = i * 0x20, info = 3 * 0x20 + i * 0x28;
    list.u16(at, i + 1).u32(at + 4, i ? align(data[0].length, 32) : 0).u32(at + 0xC, 60 << 24 | RATE, sample.length, 0, i ? sample.length : 0, info);
    list.u16(info, 8).u8(info + 2, data[i][0], data[i][0]).s16(info + 8, ...PREDICTORS.flat());
  });
  list.u16(2 * 0x20, 0xFFFF);
  const header = new Data(0x20), parts = [project.bytes, list.bytes, programs, ...data];
  let at = 0x20;
  const padded = parts.map((part, i) => {
    if (i < 4) {
      header.u32(i * 8, at);
    }
    const whole = new Uint8Array(align(part.length, 32));
    whole.set(part);
    at += whole.length;
    return whole;
  });
  return join(header.bytes, ...padded);
}
