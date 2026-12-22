// Finds out what the game expects on its disc, from the game's own tables, for the made-up disc.
// Needs a finished build of the game.
import { readdirSync, readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const root = fileURLToPath(new URL('../../', import.meta.url));

// Where the game's variables are in the console's memory: { name: address }.
export function readAddresses() {
  const lines = readFileSync(`${root}build/port/generated/addresses.txt`, 'latin1').trim().split('\n');
  return Object.fromEntries(lines.map((line) => line.split(' ')).map(([address, , , , , name]) => [name, parseInt(address, 16)]));
}

// The game's static data, from the finished module: ascending guest addresses, big-endian numbers.
function readData() {
  const image = readFileSync(`${root}build/port/game.wasm`);
  const memory = Buffer.alloc(0x1000000), symbols = new Map(Object.entries(readAddresses()));
  let at = 8;
  const number = () => {
    let value = 0, shift = 0, byte;
    do {
      byte = image[at++];
      value += (byte & 0x7F) * 2 ** shift;
      shift += 7;
    } while (byte & 0x80);
    return value;
  };
  while (at < image.length) {
    const kind = image[at++], size = number(), end = at + size;
    if (kind === 11) {
      for (let count = number(); count; count--) {
        at += 2; // an active segment, with a constant address
        const address = number();
        at += 1;
        const length = number(), last = 0x400FFFF - address; // see port/include/guest_layout.h
        for (let i = 0; i < length && last < memory.length; i++) {
          memory[last - i] = image[at + i];
        }
        at += length;
      }
    }
    at = end;
  }
  return { memory, symbols };
}

// Where the files of matches and menus with models are, see fake-match.js: { kind: [entries of the game's list] }.
function readMatch({ memory, symbols }) {
  const list = (name, count) => Array.from({ length: count }, (_, i) =>
    [0, 4, 8, 12].map((at) => memory.readUInt32BE(symbols.get(name) + i * 16 + at)));
  return {
    stadiums: list('lbl_800EFBE8', 21), extras: list('lbl_3_data_10ACC', 7), players: list('lbl_800F1D78', 54 * 19),
    things: list('lbl_800EE910', 2), effects: list('lbl_3_data_11380', 1), moreEffects: list('lbl_3_data_115EC', 1),
    menuPlayers: [...list('lbl_2_data_241C', 54), ...list('lbl_2_data_2F990', 13), ...list('lbl_2_data_2FA60', 54)],
    toyField: list('lbl_2_data_2FE48', 1), fieldThings: list('lbl_2_data_2FE58', 1), oneThing: list('lbl_800EE930', 1),
    signs: list('lbl_3_data_225F0', 3).slice(1, 2), cameras: list('lbl_3_data_20FDC', 1), pack: list('lbl_800F1D68', 1), packed: list('lbl_800EFD38', 515),
  };
}

// Which animations place others, by file of sprites: { offset of the file: { number of the
// animation: how many layers it needs } }. The game knows such a file by a number while it is
// loaded. A list of SpaniDesc (32 bytes) ends with type 3. An entry can name another one as its
// parent, and is only drawn while a certain layer of the parent's animation is.
function readSprites(sources, { memory, symbols }) {
  const numbers = {}, files = {};
  const calls = (pattern) => sources.flatMap((source) => [...source.matchAll(pattern)]);
  for (const [, name] of calls(/(?:fn_(?:80034E20|2_4E878)\([^;{]*\W|\bdesc = )(lbl_\w+)(?:\[[^;]*\])?\)?;/g)) {
    const at = symbols.get(name);
    if (at === undefined) {
      continue;
    }
    for (let entry = 0; memory.readUInt16BE(at + entry * 32) < 2; entry++) {
      const parent = memory.readInt16BE(at + entry * 32 + 0x12), layer = memory.readInt16BE(at + entry * 32 + 0x1E);
      if (entry > 0 && parent >= 0 && parent < entry) {
        const animation = memory.readUInt16BE(at + parent * 32 + 2), parents = numbers[memory[at + parent * 32 + 0x14]] ??= {};
        parents[animation] = Math.max(parents[animation] ?? 0, layer + 1);
      }
    }
  }
  // The message box takes its animation and its layers from other tables, see fn_8004D0F0.
  const boxes = numbers[memory[symbols.get('lbl_800FE96C') + 32 + 0x14]];
  for (let kind = 0; kind < 11; kind++) {
    const [one, other] = memory.subarray(symbols.get('lbl_800FEAF0') + kind * 2);
    boxes[memory.readUInt16BE(symbols.get('lbl_800FEAAC') + kind * 6)] = Math.max(one, other) + 1;
  }
  // fn_80035838(&table[index], number). If the index is not a constant, take all that may follow.
  const later = [];
  for (const [, name, index, number] of calls(/fn_80035838\(&?(lbl_\w+)(?:\[(.*)\])?, (\w+)\)/g)) {
    const at = symbols.get(name), first = index === undefined ? 0 : Number(index.match(/(^|\+ )(\d+)$/)?.[2] ?? 0);
    if (at === undefined || Number.isNaN(Number(number))) {
      continue;
    }
    const file = (i) => memory.readUInt32BE(at + (first + i) * 16 + 8);
    if (index === undefined || /^\d+$/.test(index)) {
      files[file(0)] = numbers[Number(number)] ?? {};
    } else {
      later.push([file, Number(number)]);
    }
  }
  for (const [file, number] of later) {
    for (let i = 0; file(i) > 0 && file(i) < 0x1AE00000 && file(i) % 0x800 === 0; i++) {
      files[file(i)] ??= numbers[number] ?? {};
    }
  }
  return files;
}

// The entries of the files with the texts of the menus.
function readTexts(sources, { memory, symbols }) {
  const pattern = /fonts\[[1-9]\] = ARAMTransfer\((?:\(\w+\*\))?&?(lbl_\w+)(?:\[(\d+)\])?,/g;
  return sources.flatMap((source) => [...source.matchAll(pattern)]).map(([, name, index]) => {
    const entry = symbols.get(name) + (index ?? 0) * 16;
    return [0, 4, 8, 12].map((at) => memory.readUInt32BE(entry + at));
  });
}

export function readTables() {
  const tables = new Map(), music = [], sources = [], data = readData(), match = readMatch(data);
  const add = (entry) => tables.set(entry.join(), entry);
  for (const name of readdirSync(`${root}src`, { recursive: true })) {
    if (!/\.(c|inc)$/.test(name)) {
      continue;
    }
    const source = readFileSync(`${root}src/${name}`, 'latin1');
    sources.push(source);
    // { constants, flag and unpacked size, offset, packed size }
    for (const [, ...values] of source.matchAll(/\{\s*(0x0*[0-9A-F]{1,4}|0),\s*(0x[0-9A-F]{8}),\s*(0x[0-9A-F]{1,8}),\s*(0x[0-9A-F]{1,8}),?\s*\}/gi)) {
      add(values.map(Number));
    }
    for (const [, path, length] of source.matchAll(/\{\s*"([\w/]+\.adp)",\s*(0x[0-9A-F]+)/gi)) {
      music.push([path, Number(length)]);
    }
  }
  const texts = readTexts(sources, data);
  [...Object.values(match).flat(), ...texts].forEach(add);
  return { tables: [...tables.values()], music, sprites: readSprites(sources, data), texts, match };
}
