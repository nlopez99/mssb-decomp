// A made-up disc for tests. It has the files that the game looks for, at the places where it
// looks, but nothing from the real game: pictures are plain tiles, sounds are silent and most
// other files are empty. It is enough for the program to start, load and draw.

const ALIGNMENT = 0x800;

// Big-endian data of a known size.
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
  u32(at, ...values) { return this.put('setUint32', 4, at, values); }
  f32(at, ...values) { return this.put('setFloat32', 4, at, values); }
  set(at, bytes) { this.bytes.set(bytes, at); return this; }
}

const align = (value, to) => Math.ceil(value / to) * to;

export function join(...parts) {
  const joined = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
  let at = 0;
  for (const part of parts) {
    joined.set(part, at);
    at += part.length;
  }
  return joined;
}

const text = (string) => Uint8Array.from(string, (c) => c.charCodeAt(0));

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
  return new Data(words.length * 4).u32(0, ...words).bytes;
}

// ---- Pictures ----

// A tile with a frame, 16-bit color, in blocks of 4 by 4 pixels.
function tile(width, height, color) {
  const image = new Data(align(width, 4) * align(height, 4) * 2);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const frame = x < 2 || y < 2 || x >= width - 2 || y >= height - 2;
      const block = (y >> 2) * Math.ceil(width / 4) + (x >> 2);
      image.u16(block * 32 + (y & 3) * 8 + (x & 3) * 2, frame ? 0xFFFF : color);
    }
  }
  return image.bytes;
}

// White boxes instead of letters: 4 bits per pixel, in blocks of 8 by 8.
export function glyphs(width, height, wide, high) {
  const image = new Data(align(width, 8) * align(height, 8) / 2);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const [u, v] = [x % wide, y % high];
      const ink = u >= 3 && v >= 3 && u < wide - 3 && v < high - 3 ? 15 : 0;
      const at = ((y >> 3) * Math.ceil(width / 8) + (x >> 3)) * 32 + (y & 7) * 4 + (x >> 1 & 3);
      image.bytes[at] |= x & 1 ? ink : ink << 4;
    }
  }
  return image.bytes;
}

const RGB5A3 = 5, I4 = 0;

// A file of pictures, see convertTextureHeader and getTexImage in the game. Each entry is
// { width, height, format, bytes }.
export function textureFile(images) {
  const headerSize = align(images.length + 1, 1) * 0x20 + 0x20;
  const header = new Data(headerSize).u16(0, images.length);
  const parts = [header.bytes];
  let at = headerSize;
  images.forEach(({ width, height, format, bytes }, i) => {
    const entry = i * 0x20;
    header.u32(entry + 4, at).u16(entry + 0xC, height, width).u8(entry + 0x12, 1, 1).u8(entry + 0x1B, format);
    const padded = new Uint8Array(align(bytes.length, 32));
    padded.set(bytes);
    parts.push(padded);
    at += padded.length;
  });
  return join(...parts);
}

export const tiles = (count, width = 32, height = 32) => Array.from({ length: count }, (_, i) => ({
  width, height, format: RGB5A3, bytes: tile(width, height, 0x8000 | (i * 0x2F1B + 0x1DE7) & 0x7FFF),
}));

// ---- Other files ----

// Several files behind a list of their positions.
export function bundle(...files) {
  const parts = [new Data(align(files.length * 4, 32))];
  let at = parts[0].bytes.length;
  files.forEach((file, i) => {
    parts[0].u32(i * 4, at);
    at += align(file.length, 32);
  });
  return join(parts[0].bytes, ...files.map((file) => {
    const padded = new Uint8Array(align(file.length, 32));
    padded.set(file);
    return padded;
  }));
}

// The game's font: tables that turn letters into places on the sheet, see FontHeader.
function font() {
  const letters = 0x900, start = 0x40;
  const data = new Data(start + letters * 2 + 0x40);
  data.u16(0, 8);
  data.u32(4, ...[0, 0, 0, 0, 0, 0, 0, letters * 2].map((offset) => start + offset));
  for (let i = 0; i < letters; i++) {
    data.u16(start + i * 2, i);
  }
  data.u16(start + letters * 2, 0x4001);
  return data.bytes;
}

// Animated sprites, see fn_8000C194 and fn_8000BA3C. Each of the `tracks` animations moves one
// picture a little, for two seconds, and starts again. (The title waits until an animation is in
// frame 100.) `parents` are the animations that only say where others are: { number: layers }.
function sprites(tracks, images, parents) {
  const LENGTH = 120, KEY = 0x50, LAYER = 4 + 2 * KEY, WIDTH = 640, HEIGHT = 480;
  const list = 0x10, layersOf = (track) => parents[track] ?? 1;
  let end = list + 8 + tracks * 4;
  const starts = Array.from({ length: tracks }, (_, track) => {
    const start = end;
    end += 8 + 4 * (1 + layersOf(track));
    return start;
  });
  const keys = end, places = Math.max(images, 48), layers = keys + 16;
  const data = new Data(layers + places * LAYER);
  data.u16(0, WIDTH, HEIGHT).u8(5, KEY / 4).u16(6, 1).u32(8, list);
  data.u32(list, tracks);
  starts.forEach((start, track) => {
    const count = 1 + layersOf(track);
    data.u32(list + 8 + track * 4, start - list);
    data.u32(start, (count | (parents[track] ? 0x80000000 : 0)) >>> 0, 0, keys - start);
    for (let layer = 1; layer < count; layer++) {
      data.u32(start + 8 + layer * 4, layers + (track + layer - 1) % places * LAYER - start);
    }
  });
  data.u16(keys, 1, 0, LENGTH, 0, 0);
  for (let place = 0; place < places; place++) {
    const layer = layers + place * LAYER;
    data.u16(layer, 2, KEY);
    for (const [key, frame, x] of [[layer + 4, 0, 0], [layer + 4 + KEY, LENGTH, 16]]) {
      data.u16(key, 1, frame).u8(key + 4, 4).u16(key + 6, place % images).u16(key + 0xC, 1024, 1024);
      data.u16(key + 0x14, 40 + place % 8 * 70 + x, 40 + (place >> 3) * 60).u32(key + 0x1C, 0xFFFFFFFF);
    }
  }
  return data.bytes;
}

// What a screen of the game typically loads: pictures, animations, and more pictures.
function screen(size, parents = {}) {
  const images = Math.max(1, Math.min(32, Math.floor(size / 0x2000)));
  const tracks = Math.max(8, Math.min(700, Math.floor(size / 0x80)), ...Object.keys(parents).map((track) => Number(track) + 1));
  const more = size > 0x10000 ? Array.from({ length: 14 }, () => textureFile(tiles(8, 16, 16))) : [];
  const file = bundle(textureFile(tiles(images)), sprites(tracks, images, parents), ...more);
  return file.length <= size ? file : new Uint8Array(0);
}

// A file of sounds with groups of every number, but without any sounds in them. See sndPushGroup.
function sounds() {
  const GROUPS = 256, SIZE = 0x28, last = GROUPS * SIZE, end = last + SIZE;
  const project = new Data(end + 0x18);
  for (let group = 0; group < GROUPS; group++) {
    project.u32(group * SIZE, (group + 1) * SIZE).u16(group * SIZE + 4, group, 1);
    project.u32(group * SIZE + 8, end, end, end, end, end, end + 4);
  }
  project.u32(last, 0xFFFFFFFF).u16(end, 0xFFFF);
  const pool = new Data(0x40).u32(0, 0x10, 0x10, 0x10, 0x10).u32(0x10, 0xFFFFFFFF);
  const list = new Data(0x40).u32(0, 0xFFFFFFFF, 0xFFFFFFFF);
  const parts = [project, list, pool, new Data(0x40)].map((part) => part.bytes);
  const header = new Data(0x20);
  let at = header.bytes.length;
  parts.forEach((part, i) => {
    header.u32(i * 8, at);
    at += part.length;
  });
  return join(header.bytes, ...parts);
}

// ---- The movie ----

class Bits {
  bytes = [];
  free = 0;
  write(value, count) { // the highest bit first
    for (let bit = count - 1; bit >= 0; bit--) {
      if (this.free === 0) {
        this.bytes.push(0);
        this.free = 8;
      }
      this.free--;
      this.bytes[this.bytes.length - 1] |= (value >> bit & 1) << this.free;
    }
  }
  // A stream starts with its size.
  stream() { return join(new Data(4).u32(0, this.bytes.length).bytes, Uint8Array.from(this.bytes)); }
}

// One picture of an HVQM4 movie, see fn_800E4FF4. It consists of flat squares of 4 by 4 pixels.
// `color(x, y, plane)` gives their brightness and colors.
function moviePicture(width, height, color) {
  const streams = Array.from({ length: 16 }, () => new Bits());
  const [kinds, , , , luma, , , cb, , , cr] = streams;
  // Each stream that needs a code starts with it. This one says that all squares are plain ones.
  kinds.write(0, 1);
  kinds.write(8, 8);
  streams[1].write(0, 9); // runs of length 0
  // All differences from -128 to 127, with 8 bits each.
  const tree = (first, count) => {
    if (count === 1) {
      luma.write(0, 1);
      luma.write(first, 8);
      return;
    }
    luma.write(1, 1);
    tree(first, count / 2);
    tree(first + count / 2, count / 2);
  };
  tree(0, 256);
  [luma, cb, cr].forEach((stream, plane) => {
    const wide = width / (plane ? 8 : 4), high = height / (plane ? 8 : 4);
    let above = new Array(wide + 1).fill(0x7F);
    for (let y = 0; y < high; y++) {
      const row = new Array(wide + 1).fill(0x7F);
      let expected = above[0];
      for (let x = 0; x < wide; x++) {
        row[x] = color(x, y, plane);
        let difference = row[x] - expected;
        for (; difference >= 127; difference -= 127) { stream.write(127, 8); }
        for (; difference <= -128; difference += 128) { stream.write(-128, 8); }
        stream.write(difference & 0xFF, 8);
        expected = above[x + 1] + row[x] + 1 >> 1;
      }
      above = row;
    }
  });
  const header = new Data(0x48).u8(0, 0, 4), parts = [header.bytes];
  let at = 0;
  // The order in the header: kinds and runs of both, then values, scales and pixels per plane.
  streams.forEach((stream, i) => {
    header.u32(8 + i * 4, at);
    parts.push(stream.stream());
    at += parts.at(-1).length;
  });
  return join(...parts);
}

// A movie of colored bars that move, with a tone.
export function movie(size, { width = 320, height = 224, frames = 60 } = {}) {
  const RATE = 32028, DURATION = 33333, SAMPLES = Math.round(RATE * DURATION / 1e6);
  const record = (kind, type, number, data) => join(new Data(12).u16(0, kind, type).u32(4, data.length + 4, number).bytes, data);
  const records = [];
  for (let i = 0; i < frames; i++) {
    // Sound in 4 bits per sample, both sides alike: three steps up, three steps down.
    const tone = new Uint8Array(SAMPLES);
    for (let n = 0; n < SAMPLES; n++) {
      tone[n] = (n % 32 < 16 ? 0x33 : 0xBB);
    }
    records.push(i === 0 ? record(0, 1, SAMPLES + 1, join(new Uint8Array([0, 40, 0, 40]), tone)) : record(0, 0, SAMPLES, tone));
    records.push(record(1, 0x10, i, moviePicture(width, height, (x, y, plane) => {
      const bar = ((x << (plane ? 1 : 0)) + i >> 3) % 8;
      // The game's color table has no room for much stronger colors than these.
      return plane === 0 ? 60 + bar * 16 + (y >> 2) : plane === 1 ? 96 + bar * 8 : 160 - bar * 8;
    })));
  }
  const body = join(...records);
  const header = new Data(0x44 + 0x14).set(0, text('HVQM4 1.3'));
  header.u32(0x10, 0x44, body.length + 0x14, 1, frames, frames, DURATION, 0x20000, 0, 0x4000);
  header.u16(0x34, width, height).u8(0x38, 2, 2).u8(0x3C, 2, 16).u32(0x40, RATE);
  header.u32(0x44, 0, body.length, frames, frames, 0x1000000);
  const file = join(header.bytes, body), all = new Uint8Array(size);
  all.set(file);
  return all;
}

// The only entries that belong to the archive of programs.
const PROGRAM_SIZES = [0x401027E4, 0x402220F8, 0x4005912C];
const MOVIE = { offset: 0x12000, size: 0x5233458 };
// Where the files of sounds are, see lbl_800EF508.
const isSounds = (offset) => offset >= 0x07742000 && offset < 0x08E77000;

// The start of a program module. The program itself is part of the port.
const program = (id) => new Data(0x4C).u32(0, id).u32(0x20, 0x20).bytes;

// What is where in the archives, as in src/static/static_800096DC.c.
function contents() {
  const sheet = { width: 1012, height: 198, format: I4, bytes: glyphs(1012, 198, 22, 22) };
  const small = { width: 828, height: 108, format: I4, bytes: glyphs(828, 108, 18, 18) };
  return {
    programs: { 0x800: program(2), 0x5B800: program(3), 0x150000: program(1) },
    data: {
      0x08E77000: bundle(...[sheet, small, small, small].map((image) => textureFile([image]))),
      0x08E97000: textureFile(tiles(9, 16, 8)),
      0x08E8B800: font(),
      [MOVIE.offset]: movie(0x100000),
    },
  };
}

// ---- The disc ----

// The table of files. Folders have to come before what is in them.
function fileTable(files) {
  const root = { children: new Map() };
  for (const [path, place] of files) {
    const names = path.split('/'), name = names.pop();
    let folder = root;
    for (const part of names) {
      if (!folder.children.has(part)) {
        folder.children.set(part, { children: new Map() });
      }
      folder = folder.children.get(part);
    }
    folder.children.set(name, place);
  }
  const entries = [], names = [];
  let nameSize = 0;
  const visit = (name, node, parent) => {
    const index = entries.length;
    entries.push([nameSize, 0, 0]);
    names.push(text(`${name}\0`));
    nameSize += name.length + 1;
    if (node.children) {
      for (const [childName, child] of node.children) {
        visit(childName, child, index);
      }
      entries[index] = [0x1000000 | entries[index][0], parent, entries.length];
    } else {
      entries[index] = [entries[index][0], node.offset, node.length];
    }
  };
  visit('', root, 0);
  return join(new Data(entries.length * 12).u32(0, ...entries.flat()).bytes, ...names);
}

// `tables` are the entries [constants, flag and size, offset, packed size] of the game's own
// lists of files, `music` the names and sizes of the files next to the archives, and `sprites`
// says which animations place others. See tables.mjs.
export function makeDisc({ tables, music = [], sprites = {} }) {
  const parts = []; // { offset, bytes() }
  const PROGRAMS = 0x100000, DATA = 0x300000, DATA_SIZE = 0x1AE00000;
  const { programs, data } = contents(), silence = sounds();
  const add = (base, own) => {
    for (const [constants, size, offset, packedSize] of tables) {
      const packed = size >>> 30 !== 0, length = size & 0xFFFFFFF;
      // Some lists are about files inside of larger ones, which the game keeps in auxiliary memory.
      const nested = offset % ALIGNMENT !== 0 || (offset > MOVIE.offset && offset < MOVIE.offset + MOVIE.size);
      if ((base === PROGRAMS) !== PROGRAM_SIZES.includes(size) || (base === DATA && nested)) {
        continue;
      }
      parts.push({
        offset: base + offset, length: align(packedSize, 32), own: own[offset] !== undefined || isSounds(offset),
        empty: !packed && !own[offset] && !isSounds(offset),
        make() {
          const bytes = new Uint8Array(Math.max(length, own[offset]?.length ?? 0));
          const content = own[offset] ?? (isSounds(offset) ? silence : packed ? screen(length, sprites[offset]) : new Uint8Array(0));
          if (content.length > (packed ? length : packedSize)) {
            throw new Error(`the made-up file at ${offset.toString(16)} is ${content.length - length} bytes too large`);
          }
          bytes.set(content);
          return packed ? pack(bytes, constants) : bytes;
        },
      });
    }
  };
  add(PROGRAMS, programs);
  add(DATA, data);
  const files = [['aaaa.dat', { offset: PROGRAMS, length: 0x180000 }], ['ZZZZ.dat', { offset: DATA, length: DATA_SIZE }]];
  let end = DATA + DATA_SIZE;
  for (const [name, length] of music) {
    files.push([name, { offset: end, length }]);
    end += align(length, ALIGNMENT);
  }
  const list = fileTable(files);
  const header = new Data(0x440).set(0, text('GYQE01')).u32(0x1C, 0xC2339F3D).set(0x20, text('MADE-UP DISC FOR TESTS'))
    .u32(0x424, 0x4000, list.length, list.length);
  parts.push({ offset: 0, length: 0x440, make: () => header.bytes }, { offset: 0x4000, length: list.length, make: () => list });
  parts.sort((a, b) => a.offset - b.offset);

  const made = new Map();
  const read = (offset, length) => {
    const result = new Uint8Array(length);
    for (const part of parts) {
      if (part.offset >= offset + length || part.offset + part.length <= offset) {
        continue;
      }
      if (!made.has(part)) {
        const bytes = part.make();
        if (bytes.length > part.length) {
          throw new Error(`the file at ${part.offset.toString(16)} is ${bytes.length - part.length} bytes too large`);
        }
        made.set(part, bytes);
      }
      const from = Math.max(0, offset - part.offset), to = Math.max(0, part.offset - offset);
      result.set(made.get(part).subarray(from, from + length - to), to);
    }
    return result;
  };
  return { size: end, read, parts, archive: DATA };
}

// The whole disc as a file for the page. Nearly all of it is empty, and that part is shared.
export function toFile(disc, name = 'made-up.iso') {
  const empty = new Blob([new Uint8Array(1 << 24)]), pieces = [];
  let at = 0;
  const leaveEmpty = (to) => {
    for (; at < to; at += Math.min(to - at, empty.size)) {
      pieces.push(to - at < empty.size ? empty.slice(0, to - at) : empty);
    }
  };
  for (const part of disc.parts) {
    if (part.offset >= at && !part.empty) {
      leaveEmpty(part.offset);
      const bytes = part.make();
      pieces.push(bytes);
      at += bytes.length;
    }
  }
  leaveEmpty(disc.size);
  return new File(pieces, name);
}
