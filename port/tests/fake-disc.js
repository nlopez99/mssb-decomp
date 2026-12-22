// A made-up disc for tests. It has the files that the game looks for, at the places where it
// looks, but nothing from the real game: pictures are plain tiles, sounds are beeps and most
// other files are empty. It is enough for the program to start, load and draw.

import { Data, align, bundle, join, pack } from './fake-data.js';
import { matchFiles } from './fake-match.js';
import { I4, glyphs, sprites, textureFile, tiles } from './fake-pictures.js';
import { sounds } from './fake-sounds.js';

const ALIGNMENT = 0x800;

const text = (string) => Uint8Array.from(string, (c) => c.charCodeAt(0));

// ---- Other files ----

// The texts of a menu, see RelocTable: where each one is, and then its letters. 0x4000 ends a text.
function texts(size) {
  const LETTERS = 4, all = 8 * (LETTERS + 1) * 2, count = Math.min(2000, (size - 4 - all) >> 2);
  const data = new Data(4 + count * 4 + all).u16(0, count);
  for (let i = 0; i < count; i++) {
    data.u32(4 + i * 4, 4 + count * 4 + i % 8 * (LETTERS + 1) * 2);
  }
  return data.u16(4 + count * 4, ...Array.from({ length: 8 }, (_, i) => [40 + i, 50 + i, 60 + i, 70 + i, 0x4000]).flat()).bytes;
}

// The game's font, see FontHeader. The first texts are tables that turn letters into places on the sheet.
function font(size) {
  const letters = 0x900, tables = letters * 2 + 2, data = new Data(size).set(0, texts(size - tables));
  data.u32(4, ...[0, 0, 0, 0, 0, 0, 0, letters * 2].map((offset) => size - tables + offset));
  return data.u16(size - tables, ...Array.from({ length: letters }, (_, i) => i), 0x4001).bytes;
}

// What a screen of the game typically loads: pictures, animations, and more pictures. The size is
// given, so this takes the largest version that fits, also after `store` has packed it.
function screen(size, packedSize, store, parents = {}) {
  const tracksNeeded = Math.max(8, ...Object.keys(parents).map((track) => Number(track) + 1));
  const versions = [[32, 700, 13, 64, 16], [16, 700, 13, 64, 16], [8, 700, 13, 64, 8], [8, 700, 10, 64, 8], [8, 700, 4, 64, 8],
    [8, 350, 4, 64, 8], [8, 100, 13, 32, 0], [8, 100, 4, 32, 0], [4, 30, 4, 8, 0], [1, 1, 1, 2, 0]];
  for (const [images, tracks, layers, entries, more] of versions) {
    const others = more ? Array.from({ length: 14 }, () => textureFile(tiles(8, more, more))) : [];
    const file = bundle(textureFile(tiles(images)), sprites(Math.max(tracks, tracksNeeded), images, parents, layers, entries), ...others);
    if (file.length > size) {
      continue;
    }
    const stored = store(file);
    if (stored.length <= packedSize) {
      return stored;
    }
  }
  return store(new Uint8Array(0));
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
  const film = movie(0x100000);
  return {
    programs: { 0x800: program(2), 0x5B800: program(3), 0x150000: program(1) },
    data: {
      0x07742000: sounds(0x1E), // the group that stays loaded
      0x08E77000: bundle(...[sheet, small, small, small].map((image) => textureFile([image]))),
      0x08E97000: textureFile(tiles(9, 16, 8)),
      0x08E8B800: font,
      [MOVIE.offset]: film, 0x05245800: film, 0x0557A000: film,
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
// lists of files, `music` the names and sizes of the files next to the archives, `sprites` says
// which animations place others, and `match` where the files of a match are. See tables.mjs.
// With `heavy`, players and stadiums are as large as the real ones.
export function makeDisc({ tables, music = [], sprites = {}, texts: menus = [], match = {} }, { heavy = false } = {}) {
  const parts = []; // { offset, bytes() }
  const PROGRAMS = 0x100000, DATA = 0x300000, DATA_SIZE = 0x1AE00000;
  const { programs, data } = contents(), silence = sounds();
  Object.assign(data, matchFiles(match, heavy), Object.fromEntries(menus.map(([, , offset]) => [offset, texts])));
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
          const store = (content) => {
            if (content.length > (packed ? length : packedSize)) {
              throw new Error(`the made-up file at ${offset.toString(16)} is ${content.length - length} bytes too large`);
            }
            const bytes = new Uint8Array(Math.max(length, content.length));
            bytes.set(content);
            return packed ? pack(bytes, constants) : bytes;
          };
          const made = (typeof own[offset] === 'function' ? own[offset](length) : own[offset]) ?? (isSounds(offset) ? silence : undefined);
          return made ? store(made) : packed ? screen(length, align(packedSize, 32), store, sprites[offset]) : store(new Uint8Array(0));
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
