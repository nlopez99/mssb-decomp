// The original compiler's code inside the port, for compare.mjs. port/tools/original.py links it and
// port/src/original/powerpc.c runs it. Here the two come together.
import { readFileSync } from 'node:fs';

import { HeadlessGame, MASK, MEMORY, Memory, REACH, addresses } from './headless.mjs';

const build = (name) => readFileSync(new URL(`../../build/port/${name}`, import.meta.url));

const CODE = 0x10000000; // see powerpc.c
const ADDR32 = 1, ADDR16_LO = 4; // kinds of relocations, see original.py
const VARIADIC = 4, REPLACES = 8; // see powerpc.c
const CLOCKS = [[0xF8, [9, 0xA7, 0xEC, 0x80]], [0xFC, [0x1C, 0xF7, 0xC5, 0x80]]]; // 162 and 486 MHz, at fixed addresses
const PORT_STACK = 0x40000; // The port's stack ends here. Below it is what only the original needs.
const CACHE = 0xE0000000; // the locked cache, which only the original uses
const PROCESSOR = ['__MTGQR5', '__MTGQR6', '__MTGQR7', 'SKNInit'];
const REASONS = ['bad address', 'unknown instruction', 'call to a bad address', 'too many instructions', 'too many nested calls',
  'missing function', 'the game stopped with an error message, line'];
// Functions with a version for this port that has to give the original's results.
const MATHS = /^PS(MTX|VEC|QUAT)/;
// These keep a copy of each matrix, which the port does not need.
export const SKINNING = ['fn_800BF2A8', 'SKNIt'];
export const BAD_ADDRESS = 0, BAD_TARGET = 2; // the reasons that a test can do something about
export const FUSED = 1, ESTIMATE = 2; // ways in which the console's arithmetic differs from the port's

const image = build('original/original.bin');
export const { functions, fill, constants, code: codeSize, smallData } = JSON.parse(build('original/original.json'));
functions.forEach((f, id) => { f.id = id; });

const byCode = functions.filter((f) => f.size).sort((a, b) => a.code - b.code);
const helpers = byCode.filter(({ name }) => /^__(save|restore)_[fg]pr$/.test(name));

// The function that contains an address of the code.
export function functionAt(address) {
  let low = 0, high = byCode.length;
  while (low < high) {
    const middle = (low + high) >> 1;
    byCode[middle].code <= address ? low = middle + 1 : high = middle;
  }
  const f = byCode[low - 1];
  return f && address < f.code + f.size ? f : undefined;
}

// Puts the original's code and constants into a new instance.
export class Original {
  constructor(exports, { ways = 0, limit = 0 } = {}) {
    this.exports = exports;
    this.memory = new Memory(exports.memory.buffer);
    exports.__wasm_call_ctors(); // each function announces itself
    const words = new Uint32Array(exports.memory.buffer, exports.original_code(), codeSize / 4);
    for (let i = 0; i < words.length; i++) {
      words[i] = image.readUInt32BE(i * 4);
    }
    // The contents of the original's variables. The port has most of them already. It lacks unnamed
    // constants, and tables that the compiler has replaced with their contents: all of them are zero.
    this.missing = [];
    this.low = [...CLOCKS];
    this.changed = []; // variables that start with other contents
    let from = codeSize;
    const { memory } = this, fills = new Map(fill.filter(([, at]) => at < CODE).map(([, at, id]) => [at, exports.original_entry(id)]));
    for (const [address, size, name] of constants) {
      const contents = Uint8Array.from({ length: size }, (_, i) => {
        const entry = fills.get((address + i) & ~3);
        return entry === undefined ? image[from + i] : entry >>> (24 - ((address + i) & 3) * 8);
      });
      from += size;
      if (address < PORT_STACK) {
        this.low.push([address, contents]);
        continue;
      }
      const unnamed = name.startsWith('@') || name.startsWith('...'), before = contents.map((_, i) => memory.u8(address + i));
      if (unnamed || (before.every((byte) => byte === 0) && contents.some((byte) => byte !== 0))) {
        contents.forEach((byte, i) => memory.put8(address + i, byte));
        unnamed || this.missing.push(name);
      } else if (contents.some((byte, i) => byte !== before[i])) {
        this.changed.push({ address, size, name, contents, before });
      }
    }
    for (const [kind, at, id] of fill) {
      const entry = exports.original_entry(id), n = (at - CODE) / 4;
      if (at >= CODE) {
        words[n] = kind === ADDR32 ? entry
          : (words[n] & 0xFFFF0000) | (kind === ADDR16_LO ? entry & 0xFFFF : (entry + 0x8000) >>> 16);
      }
    }
    this.configure({ ways, limit });
    this.setLow();
    exports.original_stops(functions.find(({ name }) => name === 'OSPanic').id);
    // Functions that this build has in both versions. The original's code always calls the original's
    // version of functions with variable arguments, which cannot switch, and of those that set up the
    // processor, which are empty in the port.
    this.both = [];
    this.replaced = []; // the port has its own version, and only that can be in use during a game
    for (const f of functions) {
      if (f.file !== '-') {
        const kind = exports.original_kind(f.id);
        exports.original_place(f.id, f.code);
        exports.original_use(f.id, kind & REPLACES ? 0 : 1);
        if (!(kind & (REPLACES | VARIADIC)) && exports.original_entry(f.id) && !PROCESSOR.includes(f.name)) {
          this.both.push(f.id);
        } else if (kind & REPLACES && MATHS.test(f.name)) {
          this.replaced.push(f.id);
        }
      }
    }
  }

  setLow() {
    for (const [address, contents] of this.low) {
      contents.forEach((byte, i) => this.memory.put8(address + i, byte));
    }
  }

  // How the interpreter works: with which arithmetic, after how many instructions it gives up,
  // whether it keeps a list of what it loads, whether new frames contain what earlier ones left,
  // and with which random numbers instead of that, see `spoil`.
  configure({ ways = 0, limit = 0, log = false, keep = false, garbage = 0 } = {}) {
    const { exports } = this;
    exports.original_settings(smallData, exports.port_wide_result.value, ways & FUSED ? 1 : 0, ways & ESTIMATE ? 1 : 0, limit, log ? 1 : 0,
      keep ? 1 : 0, garbage, helpers[0].code, helpers.at(-1).code + helpers.at(-1).size);
  }

  // Uses the original's version of these functions, and the port's version of all others.
  use(ids) {
    const wanted = new Set(ids);
    for (const id of this.both) {
      this.exports.original_use(id, wanted.has(id) ? 1 : 0);
    }
  }

  // With garbage, only these functions find random numbers in registers and frames.
  spoil(ids) {
    const wanted = new Set(ids);
    for (const id of this.both) {
      this.exports.original_spoil(id, wanted.has(id) ? 1 : 0);
    }
  }

  // All frames of the original's functions, those in use and what is left of others.
  get stack() {
    const end = Memory.host(this.exports.original_stack(), 1) + 1;
    return this.memory.bytes.subarray(end - this.exports.original_stack_size(), end);
  }

  // Functions that have run so far.
  reached() {
    const flags = new Uint8Array(this.exports.memory.buffer, this.exports.original_reached(), codeSize / 4);
    return functions.filter((f) => f.file !== '-' && flags[(f.code - CODE) / 4]);
  }

  forget() {
    new Uint8Array(this.exports.memory.buffer, this.exports.original_reached(), codeSize / 4).fill(0);
  }

  // Explains an error of the interpreter, with the functions that were running.
  fault(reason, pc, value, stack) {
    const name = (at) => { const f = functionAt(at); return f ? `${f.name}+0x${(at - f.code).toString(16)}` : `0x${at.toString(16)}`; };
    const callers = [];
    for (let frame = this.memory.u32(stack), n = 0; frame && frame < MASK && n < 12; n++) {
      const back = this.memory.u32(frame + 4);
      if (functionAt(back)) {
        callers.push(name(back));
      }
      frame = this.memory.u32(frame);
    }
    const what = reason === 5 ? functions[value]?.name : `0x${(value >>> 0).toString(16)}`;
    const error = new Error(`${REASONS[reason]} ${what} in ${name(pc)}, called from ${callers.join(', ')}`);
    return Object.assign(error, { reason, value: value >>> 0 });
  }
}

// ---- A game with both ----

export class ComparedGame extends HeadlessGame {
  // `module` is the comparison build. `options` are those of HeadlessGame, and in `original` those
  // of Original.
  constructor(module, { original, ...options } = {}) {
    super(module, options);
    this.options = original;
  }

  imports() {
    return { ...super.imports(), original_fault: (...values) => { throw this.original.fault(...values); } };
  }

  async start(resetCode) {
    const { instantiate } = WebAssembly;
    WebAssembly.instantiate = async (...values) => {
      // While `calls` is a list, what the program asks the page for only goes in there.
      const { env } = values[1];
      for (const [name, answer] of Object.entries(env)) {
        if (name !== 'original_fault' && name !== 'fatal') {
          env[name] = (...asked) => {
            if (!this.calls) {
              return answer(...asked);
            }
            if (this.calls.push([name, ...asked]) > 10000) {
              throw new Error('endless calls to the page');
            }
            return 0;
          };
        }
      }
      const instance = await instantiate.apply(WebAssembly, values);
      this.original = new Original(instance.exports, this.options);
      return instance;
    };
    try {
      await super.start(resetCode);
    } finally {
      WebAssembly.instantiate = instantiate;
    }
    this.stackPointer = this.exports.__stack_pointer.value;
  }

  // The graphics commands of the last frame, and older ones where it had fewer. They run downwards.
  commands() {
    const end = this.exports.original_commands();
    return this.memory.bytes.subarray(end - COMMAND_BYTES, end);
  }

  // Continues from where another game is, between two frames.
  copy(game) {
    const buffers = CACHE_BUFFERS.map((address) => [address, this.memory.u32(address)]);
    this.bytes.set(game.bytes.subarray(0, MEMORY));
    this.original.setLow();
    for (const [address, value] of buffers) {
      if (value >= CACHE && game.memory.u32(address) === 0) {
        this.memory.put32(address, value);
      }
    }
    this.parts.card.set(game.parts.card);
    this.saved = game.saved;
    this.frames = game.frames;
    this.restartCode = game.restartCode;
    this.exports.__stack_pointer.value = game.exports.__stack_pointer.value;
  }
}

// ---- Finding differences ----

export const variables = readFileSync(new URL('../../build/port/generated/addresses.txt', import.meta.url), 'latin1').trim().split('\n')
  .map((line) => { const [address, size, , , , name] = line.split(' '); return { address: parseInt(address, 16), size: parseInt(size, 16), name }; });
// Where the original keeps pointers into the locked cache.
const CACHE_BUFFERS = Array.from({ length: 14 }, (_, i) => addresses.lbl_803CB6FC + i * 4);
const FIXED_START = variables[0].address, LAST = variables.at(-1), HEAPS = (LAST.address + LAST.size + 63) & ~31;
export const HEAPS_END = HEAPS + 0x1800000;

// A name for an address: a variable of the game or a place in its heaps.
export function describe(address) {
  if (address < FIXED_START) {
    return `port data 0x${address.toString(16)}`;
  }
  if (address >= HEAPS) {
    return `heap 0x${address.toString(16)}`;
  }
  let low = 0, high = variables.length;
  while (low < high) {
    const middle = (low + high) >> 1;
    variables[middle].address <= address ? low = middle + 1 : high = middle;
  }
  const { address: start, name } = variables[low - 1];
  return address === start ? name : `${name}+0x${(address - start).toString(16)}`;
}

const NEAR = 0x4000; // how deep the port's stack is where it matters
const COMMAND_BYTES = 0x100000; // see commands.c
// Where the fielders run to. In Toy Field the original finds these numbers on its stack, see fn_3_57BB4.
// Addresses that lie there are as good as zero: as numbers they are smaller than 1e-35.
const TARGETS = new Set(Array.from({ length: 9 }, (_, i) => [0x14, 0x1C, 0x20, 0x24].map((field) => addresses.g_Fielders + i * 0x268 + field)).flat());
// The guest address of a byte in the program's memory.
describe.address = (host) => ((host - REACH) ^ MASK) & MASK;

// Floating-point numbers that are equal although their bits are not: both kinds of zero, and results
// of impossible calculations.
export const alike = (x, y) => ((x | y) & 0x7FFFFFFF) === 0 || ((x & 0x7FFFFFFF) > 0x7F800000 && (y & 0x7FFFFFFF) > 0x7F800000);
// Numbers that differ in the last digits only, because of another order of the same calculation.
export const nearly = (x, y) => {
  const exponent = x >>> 23 & 0xFF;
  return Math.abs((x | 0) - (y | 0)) <= 8 && exponent > 90 && exponent < 170;
};

// Where two streams of graphics commands differ: how many bytes were before, and one number of each.
export function commandDifferences(mine, theirs) {
  const found = [], { length } = mine;
  if (mine.equals(theirs)) {
    return found;
  }
  for (let i = length - 1; i >= 0; i--) {
    if (mine[i] !== theirs[i]) {
      // A number can start at any byte.
      const pairs = [i, i - 1, i - 2, i - 3].filter((at) => at >= 0 && at + 4 <= length)
        .map((at) => [mine.readUInt32LE(at), theirs.readUInt32LE(at)]);
      if (!pairs.some(([x, y]) => alike(x, y))) {
        found.push([length - 1 - i, ...(pairs.find(([x, y]) => nearly(x, y)) ?? pairs.at(-1) ?? [mine[i], theirs[i]])]);
      }
      i -= 3;
    }
  }
  return found;
}

// Compares the words of two games from `start` to `end` in guest memory. Pointers to equal constants
// and into the stacks count as equal, because the two versions keep those at different places.
// `unused` has addresses that only the original writes to.
export function differences(port, other, { start = PORT_STACK, end = HEAPS_END, unused = new Set() } = {}) {
  const from = Memory.host(end - 4, 4), to = Memory.host(start, 4) + 4, found = [], BLOCK = 0x4000;
  const a = port.memory, b = other.memory;
  const stack = other.exports.original_stack(), stackEnd = stack + other.exports.original_stack_size();
  const { port_wide_result: { value: result }, port_left_on_stack: { value: left } } = port.exports;
  const own = [result, result + 4, left]; // The port's own variables: the result of the last call, and see rep_AC8.c.
  const sameContents = (x, y) => {
    if (x < PORT_STACK || x >= HEAPS || y < FIXED_START || y >= HEAPS) {
      return false;
    }
    const text = a.text(x);
    if (text.length > 1 || text === b.text(y)) {
      return text === b.text(y);
    }
    return [0, 1, 2, 3, 4, 5, 6, 7].every((i) => a.u8(x + i) === b.u8(y + i));
  };
  for (let block = from; block < to; block += BLOCK) {
    const last = Math.min(block + BLOCK, to);
    if (a.bytes.compare(b.bytes, block, last, block, last) === 0) {
      continue;
    }
    for (let at = block; at < last; at += 4) {
      const x = a.view.getUint32(at, true), y = b.view.getUint32(at, true);
      if (x === y || alike(x, y)) {
        continue;
      }
      const onStacks = x < PORT_STACK && ((y >= stack && y < stackEnd) || (x > PORT_STACK - NEAR && y > PORT_STACK - NEAR && y < PORT_STACK));
      const isBuffer = x === 0 && y >= CACHE && y < CACHE + 0x4000;
      const address = ((at + 3 - REACH) ^ MASK) & MASK;
      if (!onStacks && !isBuffer && !(x === 0 && y < MASK && TARGETS.has(address)) && !own.includes(address) && !(x === 0 && unused.has(address)) && !sameContents(x, y)) {
        found.push([address, x, y]);
      }
    }
  }
  return found.sort((x, y) => x[0] - y[0]);
}
