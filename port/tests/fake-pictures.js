// Pictures and sprites for the made-up disc.
import { Data, align, join } from './fake-data.js';

export const RGB5A3 = 5, I4 = 0, CMPR = 14;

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

export const tileColor = (i) => 0x8000 | (i * 0x2F1B + 0x1DE7) & 0x7FFF;

// Pictures for textureFile.
export const tiles = (count, width = 32, height = 32) => Array.from({ length: count }, (_, i) => ({
  width, height, format: RGB5A3, bytes: tile(width, height, tileColor(i)),
}));

// A picture of plain squares of 4 by 4 pixels in the compressed format, which has blocks of 8 by 8.
export function compressed(width, height, color) {
  const image = new Data(width * height / 2);
  for (let i = 0; i < width * height / 16; i++) {
    const block = i >> 2, wide = width >> 3;
    image.u16(i * 8, color((block % wide) * 2 + (i & 1), Math.floor(block / wide) * 2 + (i >> 1 & 1)));
  }
  return { width, height, format: CMPR, bytes: image.bytes };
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

// A file of pictures, see convertTextureHeader and getTexImage in the game. Each entry is
// { width, height, format, bytes }. Entries with the same bytes share them.
export function textureFile(images) {
  const headerSize = images.length * 0x20 + 0x40, places = new Map();
  const header = new Data(headerSize).u16(0, images.length);
  const parts = [header.bytes];
  let at = headerSize;
  images.forEach(({ width, height, format, bytes }, i) => {
    const entry = i * 0x20;
    if (!places.has(bytes)) {
      const padded = new Uint8Array(align(bytes.length, 32));
      padded.set(bytes);
      parts.push(padded);
      places.set(bytes, at);
      at += padded.length;
    }
    header.u32(entry + 4, places.get(bytes)).u16(entry + 0xC, height, width).u8(entry + 0x12, 1, 1).u8(entry + 0x1B, format);
  });
  return join(...parts);
}

// Animated sprites, see fn_8000C194 and fn_8000BA3C. Each of the `tracks` animations moves one
// picture a little, for two seconds, and ends. (The title waits for frame 100 of an animation, and
// a match for the end of the announcements.) `parents` are the animations that only say where
// others are: { number: layers }, counted from the last layer. The game also changes the pictures of
// some layers, counted from the first, so there are at least `least`. Only those are empty that are
// neither the first nor asked for by number. The first layer is also a table: the game finds places
// for texts, pictures and colors in its key frames, by number from the last. It has `entries`.
export function sprites(tracks, images, parents = {}, least = 13, entries = 8) {
  const LENGTH = 120, KEY = 0x50, WIDTH = 640, HEIGHT = 480, list = 0x10;
  const layersOf = (track) => Math.max(parents[track] ?? 1, least);
  let end = list + 8 + tracks * 4;
  const place = (size) => (end += size) - size;
  const starts = Array.from({ length: tracks }, (_, track) => place(8 + 4 * (1 + layersOf(track))));
  const keys = place(16);
  const layers = [[Math.min(16, tracks), entries], [Math.max(images, Math.min(48, tracks * 2)), 2]].map(([count, keys]) => (
    Array.from({ length: count }, () => ({ at: place(4 + keys * KEY), keys }))));
  const empty = place(4), data = new Data(end);
  data.u16(0, WIDTH, HEIGHT).u8(5, KEY / 4).u16(6, 1).u32(8, list);
  data.u32(list, tracks);
  for (let track = 0; track < tracks; track++) {
    const count = 1 + layersOf(track), start = starts[track];
    data.u32(list + 8 + track * 4, start - list);
    data.u32(start, (count | (parents[track] ? 0x80000000 : 0)) >>> 0, 0, keys - start);
    for (let layer = 1; layer < count; layer++) {
      const some = layers[layer === 1 ? 0 : 1], needed = layer === 1 || count - 1 - layer < (parents[track] ?? 0);
      data.u32(start + 8 + layer * 4, (needed ? some[(track + layer - 1) % some.length].at : empty) - start);
    }
  }
  data.u16(empty, 0, KEY);
  data.u16(keys, 1, 0, LENGTH, 1); // once
  for (const some of layers) {
    some.forEach(({ at, keys }, n) => {
      data.u16(at, keys, KEY);
      for (let i = 0; i < keys; i++) {
        const key = at + 4 + i * KEY, done = i / Math.max(1, keys - 1), gray = 0xFF - i;
        data.u16(key, 1, done * LENGTH).u8(key + 4, 4).u16(key + 6, (n + i) % images).u16(key + 0xC, 1024, 1024);
        data.u16(key + 0x14, 40 + n % 8 * 70 + done * 16, 40 + (n >> 3) % 6 * 60 + i % 8).u8(key + 0x1C, gray, gray, gray, 0xFF);
      }
    });
  }
  return data.bytes;
}
