// Helpers that write the console's big-endian data, for the made-up disc.

// Data of a known size.
export class Data {
  constructor(size) {
    this.bytes = new Uint8Array(size);
    this.view = new DataView(this.bytes.buffer);
  }
  put(method, size, at, values) {
    values.forEach((value, i) => { this.view[method](at + i * size, value); });
    return this;
  }
  u8(at, ...values) { return this.put('setUint8', 1, at, values); }
  u16(at, ...values) { return this.put('setUint16', 2, at, values); }
  s16(at, ...values) { return this.put('setInt16', 2, at, values); }
  u32(at, ...values) { return this.put('setUint32', 4, at, values); }
  f32(at, ...values) { return this.put('setFloat32', 4, at, values); }
  set(at, bytes) { this.bytes.set(bytes, at); return this; }
}

export const align = (value, to) => Math.ceil(value / to) * to;

export function join(...parts) {
  const joined = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
  let at = 0;
  for (const part of parts) {
    joined.set(part, at);
    at += part.length;
  }
  return joined;
}

// Several files behind a list of their positions. A missing file has position 0.
export function bundle(...files) {
  const list = new Data(align(files.length * 4, 32)), parts = [list.bytes];
  let at = list.bytes.length;
  files.forEach((file, i) => {
    if (file) {
      const padded = new Uint8Array(align(file.length, 32));
      padded.set(file);
      list.u32(i * 4, at);
      parts.push(padded);
      at += padded.length;
    }
  });
  return join(...parts);
}

// The game's compression, as unpacked by port/src/host/unpack.h.
export function pack(data, constants) {
  const countBits = constants >> 8 & 31, backBits = constants & 31;
  const longest = (1 << countBits) + 1, farthest = 1 << backBits;
  const words = [];
  let word = 0, used = 0;
  const write = (value, bits) => {
    const free = 32 - used;
    if (bits <= free) {
      word = (word | value << used) >>> 0;
      used += bits;
    } else { // the high bits come first, at the top of this word
      const rest = bits - free;
      if (free) {
        word = (word | (value >>> rest) << used) >>> 0;
      }
      words.push(word);
      word = value & (2 ** rest - 1);
      used = rest;
    }
  };
  const seen = new Map();
  for (let at = 0; at < data.length;) {
    const key = data[at] << 16 | data[at + 1] << 8 | data[at + 2];
    const from = seen.get(key);
    let count = 0;
    if (from !== undefined && at - from <= farthest) {
      while (count < longest && at + count < data.length && data[from + count] === data[at + count]) {
        count++;
      }
    }
    if (count >= 3) {
      write(0, 1);
      write(at - from - 1, backBits);
      write(count - 2, countBits);
    } else {
      count = 1;
      write(1, 1);
      write(data[at], 8);
    }
    for (; count; count--, at++) {
      if (at + 2 < data.length) {
        seen.set(data[at] << 16 | data[at + 1] << 8 | data[at + 2], at);
      }
    }
  }
  words.push(word);
  return new Data(words.length * 4).put('setUint32', 4, 0, words).bytes; // too many for u32
}
