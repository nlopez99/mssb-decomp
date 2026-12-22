// Finds the game's own lists of the files in its archives, for the made-up disc.
import { readdirSync, readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

export function readTables() {
  const root = fileURLToPath(new URL('../../src/', import.meta.url));
  const tables = new Map(), music = [];
  for (const name of readdirSync(root, { recursive: true })) {
    if (!/\.(c|inc)$/.test(name)) {
      continue;
    }
    const source = readFileSync(root + name, 'latin1');
    // { constants, flag and unpacked size, offset, packed size }
    for (const [, ...values] of source.matchAll(/\{\s*(0x0*[0-9A-F]{1,4}|0),\s*(0x[0-9A-F]{8}),\s*(0x[0-9A-F]{1,8}),\s*(0x[0-9A-F]{1,8})\s*\}/gi)) {
      tables.set(values.join(), values.map(Number));
    }
    for (const [, path, length] of source.matchAll(/\{\s*"([\w/]+\.adp)",\s*(0x[0-9A-F]+)/gi)) {
      music.push([path, Number(length)]);
    }
  }
  return { tables: [...tables.values()], music };
}
