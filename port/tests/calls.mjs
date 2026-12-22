// Calls the game's functions one by one with made-up arguments, in the port and in the original
// compiler's code, and compares the results, everything in memory, the graphics commands and the
// calls to the page. This also reaches what the made-up disc does not lead to.
//   python3 port/build.py compare && node port/tests/calls.mjs
//     [--tries 60]     how many calls for each function
//     [--seed 1]       other arguments
//     [--only a,b]     only these functions, with all details
//     [--file part]    only functions in files whose path has this part
//     [--frame 2000]   the state of the game in which the calls take place
//     [--press 0]      the random buttons that lead there, see compare.mjs
//     [--jobs 4]       how many at the same time
//     [--roundings]    also report results that differ in the last digit only
//     [--leftovers]    compare the original with itself, with random numbers in registers and frames that
//                      a function should not depend on
// Each function starts with random arguments. The interpreter tells which variables it read, and the
// next calls change some of those. Calls that reach new code are the starting point for further ones.
// Where the original followed an empty pointer, the next call has a valid one there.
import { readFileSync } from 'node:fs';
import { availableParallelism } from 'node:os';
import { parseArgs } from 'node:util';
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';

const { values: options } = parseArgs({
  args: isMainThread ? process.argv.slice(2) : workerData.args,
  options: {
    tries: { type: 'string', default: '60' }, seed: { type: 'string', default: '1' }, only: { type: 'string' },
    file: { type: 'string', default: '' }, frame: { type: 'string', default: '2000' }, press: { type: 'string', default: '0' },
    jobs: { type: 'string', default: String(availableParallelism()) }, roundings: { type: 'boolean', default: false },
    leftovers: { type: 'boolean', default: false },
  },
});
const LIMIT = 200000; // instructions, for loops that do not end
const LOADS = 4096, CALLED = 64; // what the interpreter remembers
const REPAIRS = 30; // pointers that one call may need
const CALLERS = 0x4000; // bytes of the stack for functions that would have called this one. Some overwrite them
const HANG = 30000; // milliseconds without a new call
const JOBS = 32; // at most

if (isMainThread) {
  await main();
} else {
  await work();
}

async function main() {
  const build = new URL('../../build/port/', import.meta.url);
  const module = new WebAssembly.Module(readFileSync(new URL('compare.wasm', build)));
  const names = readFileSync(new URL('original/functions.txt', build), 'utf8').split('\n').map((line) => line.split(' ')[3]);
  // Shared by all jobs: the next function, then for each job the current one and the number of calls.
  const progress = new Int32Array(new SharedArrayBuffer(4 * (1 + 2 * JOBS)));
  const started = Date.now(), totals = { functions: 0, called: 0, calls: 0, ended: 0, reached: 0, blocks: 0 }, reports = new Map();
  const add = (name, report) => {
    const known = reports.get(name) ?? { ...report, count: 0 };
    known.count++;
    reports.set(name, known);
    if (known.count === 1) {
      console.log(`${name} (${report.file})${report.kind === 'result' ? '' : `: ${report.kind}`}`);
      report.lines.forEach((line) => console.log(`    ${line}`));
    }
  };
  const run = (job) => new Promise((resolve, reject) => {
    const worker = new Worker(new URL(import.meta.url), { workerData: { module, progress, job, args: process.argv.slice(2) } });
    let last = -1, since = Date.now();
    const watch = setInterval(() => {
      const current = Atomics.load(progress, 1 + job), calls = Atomics.load(progress, 1 + JOBS + job);
      if (calls !== last) {
        [last, since] = [calls, Date.now()];
      } else if (Date.now() - since > HANG && current > 0) {
        clearInterval(watch);
        worker.terminate();
        worker.emit('hang', current - 1);
      }
    }, 1000);
    worker.on('hang', (id) => {
      add(names[id], { file: '', kind: 'the port does not return', lines: [] });
      run(job).then(resolve, reject);
    });
    worker.on('message', (message) => {
      if (message.totals) {
        Object.keys(totals).forEach((key) => { totals[key] += message.totals[key]; });
        clearInterval(watch);
        resolve();
      } else {
        add(message.name, message);
      }
    });
    worker.on('error', reject);
  });
  await Promise.all(Array.from({ length: Math.min(Number(options.jobs), JOBS) }, (_, job) => run(job)));
  const { functions, called, calls, ended, reached, blocks } = totals;
  console.log(`${calls} calls of ${functions} functions in ${Math.round((Date.now() - started) / 1000)} s. ${called} functions returned, `
    + `${ended} calls ended with an error in the original. ${reached} of ${blocks} blocks of code ran. ${reports.size} functions differ.`);
}

async function work() {
  const { BAD_ADDRESS, BAD_TARGET, ComparedGame, HEAPS_END, SKINNING, commandDifferences, constants, describe, differences, functions,
    nearly, variables } = await import('./original.mjs');
  const { MEMORY, Memory } = await import('./headless.mjs');
  const { presses } = await import('./presses.mjs');
  const { module, progress, job } = workerData;
  const [tries, seed, frame, press] = [options.tries, options.seed, options.frame, options.press].map(Number);
  const only = options.only?.split(',');

  // Both versions play the same game up to here, with the port's code.
  const start = async () => {
    const game = new ComparedGame(module, { seed: press, original: {} });
    await game.start();
    game.original.use([]);
    const buttons = presses(press, frame);
    for (let i = 0; i < frame; i++) {
      game.play(buttons[i]);
    }
    return game;
  };
  const port = await start(), original = await start(), { replaced } = original.original;
  const both = original.original.both.filter((id) => !SKINNING.includes(functions[id].name));
  const { leftovers } = options, all = leftovers ? both : [...both, ...replaced];
  // The functions that run as the original's code.
  const use = (ids) => (leftovers ? [port, original] : [original]).forEach((game) => game.original.use(ids));

  // ---- Random numbers ----

  let state = 1;
  const seedWith = (n) => { state = (Math.imul(n, 2654435761) ^ 0x9E3779B9) | 1; };
  const random = () => {
    state ^= state << 13;
    state ^= state >>> 17;
    state ^= state << 5;
    return (state >>> 0) / 4294967296;
  };
  const below = (n) => Math.floor(random() * n);
  const pick = (list) => list[below(list.length)];
  const floats = new DataView(new ArrayBuffer(8));
  const bits = (value) => { floats.setFloat32(0, value); return floats.getUint32(0); };
  const anyFloat = () => {
    const n = random();
    return n < 0.15 ? 0 : n < 0.3 ? 1 : n < 0.35 ? -1 : n < 0.5 ? random() : n < 0.7 ? (random() - 0.5) * 20
      : n < 0.9 ? (random() - 0.5) * 400 : n < 0.95 ? below(256) : (random() - 0.5) * 1e6;
  };

  // ---- Memory for arguments ----

  // Pointers lead to a part of the heap that the game has not used so far. It holds numbers of all
  // kinds, and pointers to itself.
  const ARENA = 0x40000;
  const arena = (() => {
    const { bytes } = port, zero = Buffer.alloc(ARENA);
    for (let at = 0x1F00000; at > 0x900000; at -= ARENA) {
      const from = Memory.host(at + ARENA - 1, 1);
      if (Buffer.from(bytes.buffer, from, ARENA).equals(zero)) {
        return at;
      }
    }
    throw new Error('no free memory');
  })();
  const anyPointer = () => arena + below(ARENA / 64 - 64) * 32;
  seedWith(seed);
  for (let at = arena; at < arena + ARENA; at += 4) {
    const n = random();
    const word = n < 0.35 ? 0 : n < 0.5 ? below(20) : n < 0.6 ? (below(6) << 24) | (below(6) << 16) | (below(6) << 8) | below(6)
      : n < 0.8 ? bits(anyFloat()) : n < 0.95 ? anyPointer() : 0xFFFFFFFF;
    port.memory.put32(at, word);
    original.memory.put32(at, word);
  }

  // ---- Starting over after each call ----

  const BLOCK = 0x10000;
  const games = [port, original].map((game) => ({ game, bytes: Buffer.from(game.bytes.buffer, 0, MEMORY) }));
  use(both);
  for (const each of games) {
    each.before = Buffer.from(each.bytes);
  }
  const hot = [], cold = []; // memory in use, and the rest, which calls seldom touch
  const nothing = Buffer.alloc(BLOCK), fixed = [Memory.host(0x80BF60, 1), Memory.host(0x40000, 1)];
  for (let at = 0; at < MEMORY; at += BLOCK) {
    const used = games.some(({ before }) => before.compare(nothing, 0, BLOCK, at, at + BLOCK) !== 0);
    (used || (at + BLOCK > fixed[0] && at < fixed[1]) ? hot : cold).push(at);
  }
  const isChanged = ({ bytes, before }, at) => bytes.compare(before, at, at + BLOCK, at, at + BLOCK) !== 0;
  // The blocks that the last call may have changed. The interpreter notes where it writes.
  const written = new Uint8Array(original.exports.memory.buffer, original.exports.original_written(), MEMORY / BLOCK);
  const touched = () => [...hot, ...cold.filter((at) => written[describe.address(at) >>> 16])];

  // ---- What the calls may change ----

  // Not constants: the port's code may contain their values.
  const missing = new Set(port.original.missing);
  const ranges = constants.filter(([address, , name, section]) => name.startsWith('@') || name.startsWith('...') || missing.has(name)
    || section === '.rodata' || section === '.sdata2').map(([address, size]) => [address, address + size]).sort((a, b) => a[0] - b[0]);
  const isConstant = (address) => {
    let low = 0, high = ranges.length;
    while (low < high) {
      const middle = (low + high) >> 1;
      ranges[middle][0] <= address ? low = middle + 1 : high = middle;
    }
    return low > 0 && address < ranges[low - 1][1];
  };
  const { exports } = original, lowest = exports.original_stack(), highest = lowest + exports.original_stack_size();
  const first = variables[0].address, special = variables.filter(({ name }) => /^__(float|double|extended)_/.test(name));
  const mayChange = (address) => address >= first && address < HEAPS_END && !(address >= lowest && address < highest) && !isConstant(address)
    && !special.some((v) => address >= v.address && address < v.address + 16);
  const words = new Uint32Array(exports.memory.buffer, exports.original_code());
  const reached = new Uint8Array(exports.memory.buffer, exports.original_reached());
  const CODE = 0x10000000;

  // Numbers in the function's comparisons.
  const numbersOf = (f) => {
    const found = [0, 1, 2, 3, -1];
    for (let i = (f.code - CODE) / 4; i < (f.code - CODE + f.size) / 4; i++) {
      const w = words[i], kind = w >>> 26, value = (w << 16) >> 16;
      if (kind === 10 || kind === 11 || (kind === 14 && (w >>> 16 & 31) === 0)) {
        found.push(value, value + 1, value - 1);
      }
    }
    return found;
  };
  const anyNumber = (numbers) => { const n = random(); return n < 0.6 ? pick(numbers) : n < 0.9 ? below(64) : n < 0.95 ? below(65536) : random() * 4294967296 | 0; };

  const TYPES = ['void', 's8', 'u8', 's16', 'u16', 'word', 'pointer', 'float', 'double', 'long'];
  const anyArgument = (type, numbers) => {
    switch (type) {
      case 's8': return anyNumber(numbers) << 24 >> 24;
      case 'u8': return anyNumber(numbers) & 0xFF;
      case 's16': return anyNumber(numbers) << 16 >> 16;
      case 'u16': return anyNumber(numbers) & 0xFFFF;
      case 'pointer': { const n = random(); return n < 0.85 ? anyPointer() : n < 0.9 ? 0 : pick(variables).address; }
      case 'float': return Math.fround(anyFloat());
      case 'double': return anyFloat();
      default: return anyNumber(numbers) | 0;
    }
  };
  // Another value for something that the function has read.
  const anyValue = (how, now, numbers) => {
    if (how === 5) {
      return bits(anyFloat());
    }
    if (how === 4 && now >= first && now < 0x4000000 && now % 4 === 0) {
      const n = random();
      return n < 0.5 ? anyPointer() : n < 0.8 ? now : anyNumber(numbers) >>> 0;
    }
    return how === 4 && random() < 0.15 ? anyPointer() : anyNumber(numbers) >>> 0;
  };
  const SIZES = [0, 1, 2, 2, 4, 4, 8];

  // ---- Calls ----

  const signature = (id) => {
    const params = [];
    for (let i = 0; i < 16; i++) {
      const type = exports.original_params(id, i >> 3) >>> ((i & 7) * 4) & 15;
      if (type) {
        params.push(TYPES[type]);
      }
    }
    return { params, result: TYPES[exports.original_kind(id) >>> 4 & 15] };
  };
  const signatures = new Map(all.map((id) => [id, signature(id)])); // now, because a call may overwrite them

  // Calls one version. Returns what it returned, or the error.
  const call = (game, code, id, args, params) => {
    const integers = [], numbers = [], others = leftovers && game === original;
    params.forEach((type, i) => {
      if (type === 'float' || type === 'double') {
        numbers.push(args[i]);
      } else if (type === 'long') {
        integers.push(...(integers.length % 2 ? [0] : []), args[i] >> 31, args[i]);
      } else {
        integers.push(args[i]);
      }
    });
    const { exports: e } = game;
    integers.slice(8).forEach((value, i) => e.original_put(i, value));
    for (let i = 0; i < 8; i++) {
      integers[i] ??= others ? (id + 1) * (i + 3) * 0x9E3779B1 | 0 : 0;
      numbers[i] ??= others ? (id + 1) * (i + 3) / 7 : 0;
    }
    game.calls = [];
    try {
      const word = e.original_call(code, e.original_entry(id), e.original_kind(id), ...integers.slice(0, 8), ...numbers.slice(0, 8));
      const wide = e.port_wide_result.value;
      return { word: word >>> 0, wide: [game.memory.u32(wide), game.memory.u32(wide + 4)] };
    } catch (error) {
      return { error };
    }
  };
  const apply = (game, changes) => {
    for (const { at, how, value } of changes) {
      if (SIZES[how] === 1) {
        game.memory.put8(at, value);
      } else if (SIZES[how] === 2) {
        game.memory.put8(at, value >>> 8);
        game.memory.put8(at + 1, value);
      } else {
        game.memory.put32(at, value);
      }
    }
  };
  const show = (word) => {
    floats.setUint32(0, word);
    const value = floats.getFloat32(0), size = Math.abs(value);
    return `0x${word.toString(16)}${size > 1e-9 && size < 1e10 ? ` (${+value.toPrecision(9)})` : ''}`;
  };

  // Everything in which the two versions differ after a call.
  const compare = (result, mine, theirs, blocks) => {
    const found = [];
    const note = (what, x, y) => { found.push({ what, x, y, rounding: nearly(x, y) }); };
    if (mine.error || theirs.error) {
      return [{ what: mine.error ? `port: ${mine.error.message}` : `original: ${theirs.error.message}`, x: 0, y: 0 }];
    }
    const mask = { s8: 0xFF, u8: 0xFF, s16: 0xFFFF, u16: 0xFFFF, word: 0xFFFFFFFF }[result] ?? 0;
    if ((mine.word & mask) !== (theirs.word & mask)) {
      note('result', (mine.word & mask) >>> 0, (theirs.word & mask) >>> 0);
    }
    if (['float', 'double', 'long'].includes(result) && mine.wide.join() !== theirs.wide.join()) {
      const [x, y] = [mine, theirs].map(({ wide }) => { floats.setUint32(0, wide[0]); floats.setUint32(4, wide[1]); return floats.getFloat64(0); });
      if (result === 'long') {
        note('result', mine.wide[1], theirs.wide[1]);
      } else if (x !== y && !(Number.isNaN(x) && Number.isNaN(y))) {
        note(`result ${x} instead of ${y}`, bits(x), bits(y));
      }
    }
    // The original does not call the port's functions for messages.
    const [c, d] = games.map(({ game }) => JSON.stringify(game.calls.filter(([name]) => name !== 'log')));
    if (c !== d) {
      note(`calls to the page: ${c.slice(0, 200)} instead of ${d.slice(0, 200)}`, 0, 0);
    }
    const [mineSent, theirsSent] = games.map(({ game, bytes, next }) => bytes.subarray(game.exports.original_commands(), next));
    if (mineSent.length === theirsSent.length) {
      commandDifferences(mineSent, theirsSent).forEach(([at, x, y]) => note(`graphics command byte ${at}`, x, y));
    } else {
      note(`${mineSent.length} bytes of graphics commands instead of ${theirsSent.length}`, 0, 0);
    }
    for (const at of blocks) {
      const begin = Math.max(describe.address(at + BLOCK - 1), 0x40000), end = Math.min(describe.address(at) + 1, HEAPS_END);
      for (const [address, x, y] of begin < end ? differences(port, original, { start: begin, end }) : []) {
        note(describe(address), x, y);
      }
    }
    return found;
  };

  // `called` is the function that the attempt has called, and `id` the responsible one.
  const report = (id, called, attempt, found) => {
    const f = functions[id], real = found.filter(({ rounding }) => !rounding);
    if (!real.length && !options.roundings) {
      return;
    }
    const lines = [`${functions[called].name}(${attempt.args.map((a, i) => (attempt.params[i] === 'pointer' ? `0x${a.toString(16)}` : a)).join(', ')})`
      + ` with ${attempt.changes.map(({ at, how, value }) => `${describe(at)} = ${show(value)} (${SIZES[how]})`).join(', ') || 'no changes'}`];
    for (const { what, x, y } of (real.length ? real : found).slice(0, only ? 40 : 6)) {
      lines.push(x === 0 && y === 0 ? what : `${what}: port ${show(x)}, original ${show(y)}`);
    }
    if (found.length > (only ? 40 : 6)) {
      lines.push(`and ${found.length - 6} more`);
    }
    parentPort.postMessage({ name: f.name, file: f.file, kind: real.length ? 'result' : 'rounding', lines });
  };

  // Runs one attempt in both versions, with the original's code for the functions in `ids`.
  let since = 0;
  const attemptWith = (attempt, id, code) => {
    Atomics.add(progress, 1 + JOBS + job, 1);
    if (replaced.includes(id)) {
      exports.original_use(id, code ? 1 : 0);
    }
    apply(original, attempt.changes);
    attempt.changes.forEach(({ at }) => { written[at >>> 16] = 1; });
    const theirs = call(original, code, id, attempt.args, attempt.params);
    if (theirs.error && !leftovers) {
      return { theirs };
    }
    apply(port, attempt.changes);
    const mine = call(port, leftovers ? code : 0, id, attempt.args, attempt.params);
    if (theirs.error && !mine.error) { // only because of the random numbers
      return { theirs: { ...theirs, error: null }, mine: { error: theirs.error } };
    }
    return { theirs, mine };
  };
  // Functions of the port itself do not note where they write. It is enough to look everywhere now
  // and then, and before a difference counts.
  const startOver = (everywhere = since++ % 64 === 0) => {
    const blocks = everywhere ? [...hot, ...cold] : touched();
    for (const each of games) {
      for (const at of blocks.filter((n) => isChanged(each, n))) {
        each.before.copy(each.bytes, at, at, at + BLOCK);
      }
      each.game.exports.__stack_pointer.value = each.game.stackPointer - CALLERS;
      each.game.exports.original_reset();
    }
  };
  for (const each of games) {
    each.next = each.game.exports.original_commands();
  }

  const changedBlocks = () => touched().filter((at) => games.some((each) => isChanged(each, at)));

  // The function that is responsible when a call ends differently.
  const culprit = (attempt, id, result) => {
    reached.fill(0);
    startOver(true);
    attemptWith(attempt, id, functions[id].code);
    const ran = [...both, ...(replaced.includes(id) ? [id] : [])].filter((n) => reached[(functions[n].code - CODE) / 4]);
    const differs = (ids) => {
      startOver(true);
      use(ids);
      const { theirs, mine } = attemptWith(attempt, id, ids.includes(id) ? functions[id].code : 0);
      if (theirs.error) {
        return true;
      }
      return compare(result, mine, theirs, changedBlocks()).length > 0;
    };
    let low = 0, high = ran.length;
    while (high - low > 1) {
      const middle = (low + high) >> 1;
      differs(ran.slice(0, middle)) ? high = middle : low = middle;
    }
    startOver();
    use(both);
    return ran[low] ?? id;
  };

  const totals = { functions: 0, called: 0, calls: 0, ended: 0, reached: 0, blocks: 0 };
  // What the original has read in the last call, and the function pointers that it has called.
  const loads = () => {
    const list = new Uint32Array(exports.memory.buffer, exports.original_loads(), LOADS * 3);
    return Array.from({ length: Math.min(exports.original_load_count() >>> 0, LOADS) }, (_, i) => ({ at: list[i * 3], how: list[i * 3 + 1], now: list[i * 3 + 2] }));
  };
  const calledFunctions = () => new Set(new Uint32Array(exports.memory.buffer, exports.original_called(), Math.min(exports.original_called_count() >>> 0, CALLED)));
  // Much of the game's state is empty at this moment, like that of menus and minigames. If the
  // original has followed a pointer to nowhere, the next call has a valid one in its place. Where
  // the function that it called was made up, the next call has one that only returns 0 or 1.
  const harmless = [0x38600000, 0x38600001].map((li) => exports.original_entry(both.find((id) => {
    const at = (functions[id].code - CODE) / 4;
    return functions[id].size === 8 && words[at] === li && words[at + 1] === 0x4E800020;
  })));
  const isMadeUp = ({ changes }, at) => (at >= arena && at < arena + ARENA) || changes.some((change) => change.at === at);
  const repair = (attempt, read, called, error) => {
    const { params, args, changes, repairs } = attempt;
    const isBad = (word) => error?.reason === BAD_ADDRESS && (error.value - word) >>> 0 < 0x10000;
    const isNowhere = (word) => error?.reason === BAD_TARGET && word >>> 0 === error.value;
    const isWrong = (word) => !harmless.includes(word >>> 0) && called.has(word >>> 0);
    const better = (word) => (isBad(word) ? anyPointer() : pick(harmless));
    const place = read.findLast(({ at, how, now }) => how === 4 && mayChange(at) && (isBad(now) || isNowhere(now) || (isWrong(now) && isMadeUp(attempt, at))));
    const from = args.findIndex((a, i) => ['word', 'pointer'].includes(params[i]) && (isBad(a) || isNowhere(a) || isWrong(a)));
    if (repairs >= REPAIRS || (!place && from < 0)) {
      return null;
    }
    return { params, repairs: repairs + 1,
      args: place ? args : args.map((a, i) => (i === from ? better(a) : a)),
      changes: place ? [...changes, { at: place.at, how: 4, value: better(place.now) }] : changes };
  };
  for (;;) {
    const index = Atomics.add(progress, 0, 1);
    if (index >= all.length) {
      break;
    }
    const id = all[index], f = functions[id];
    Atomics.store(progress, 1 + job, id + 1);
    if ((only && !only.includes(f.name)) || !f.file.includes(options.file)) {
      continue;
    }
    seedWith(id * 1000 + seed);
    const { params, result } = signatures.get(id), numbers = numbersOf(f), span = [(f.code - CODE) / 4, (f.code - CODE + f.size) / 4];
    const covered = () => { let n = 0; for (let i = span[0]; i < span[1]; i++) { n += reached[i]; } return n; };
    const corpus = [];
    let best = covered(), returned = false, reports = 0, next = null;
    totals.functions++;
    const anyAttempt = () => {
      const parent = corpus.length && random() < 0.85 ? pick(corpus) : null;
      const attempt = { params, args: params.map((type) => anyArgument(type, numbers)), changes: [], repairs: 0 };
      if (parent) {
        attempt.args = parent.args.map((a, i) => (random() < 0.15 ? attempt.args[i] : a));
        attempt.changes = parent.changes.filter(() => random() < 0.9);
        for (let i = parent.loads.length ? below(4) + 1 : 0; i > 0; i--) {
          const { at, how, now } = pick(parent.loads);
          attempt.changes.push({ at, how, value: anyValue(how, now, numbers) });
        }
      }
      return attempt;
    };
    for (let n = 0; (n < tries || next) && reports < 3; n += next ? 0 : 1) {
      const attempt = next ?? anyAttempt();
      next = null;
      startOver();
      totals.calls++;
      original.original.configure({ limit: LIMIT, log: true, garbage: leftovers ? n + 1 : 0 });
      leftovers && port.original.configure({ limit: LIMIT });
      const { theirs, mine } = attemptWith(attempt, id, f.code);
      // Remember what it read, for the next calls.
      const read = loads(), called = calledFunctions();
      const seen = new Map(read.filter(({ at, how, now }) => mayChange(at) && how < 6 && (how !== 4 || !called.has(now))).map((load) => [load.at, load]));
      attempt.loads = [...seen.values()];
      const now = covered();
      if (now > best || !corpus.length) {
        best = now;
        corpus.push(attempt);
      }
      next = repair(attempt, read, called, theirs.error);
      if (theirs.error || next) {
        totals.ended++;
        continue;
      }
      // With -1 as a pointer, only the console finds something at the end of a large structure.
      if (mine.error && attempt.loads.some(({ at, how, now }) => how === 4 && now >= HEAPS_END && isMadeUp(attempt, at))) {
        totals.ended++;
        continue;
      }
      returned = true;
      const matters = (found) => found.some(({ rounding }) => !rounding) || (found.length > 0 && options.roundings);
      if (matters(compare(result, mine, theirs, changedBlocks()))) {
        const flags = reached.slice(0, 0x100000);
        startOver(true);
        const again = attemptWith(attempt, id, f.code);
        const found = again.theirs.error ? [] : compare(result, again.mine, again.theirs, changedBlocks());
        if (matters(found)) {
          report(culprit(attempt, id, result), id, attempt, found);
          reports++;
        }
        reached.set(flags);
      }
    }
    if (replaced.includes(id)) {
      exports.original_use(id, 0);
    }
    totals.called += returned ? 1 : 0;
    // Every place that a branch leads to starts a block.
    const starts = new Set([span[0]]);
    for (let i = span[0]; i < span[1]; i++) {
      const w = words[i], kind = w >>> 26;
      if (kind === 16) {
        starts.add(i + ((w << 16) >> 18)).add(i + 1);
      } else if (kind === 18 && !(w & 1)) {
        starts.add(i + ((w << 6) >> 8));
      }
    }
    const blocks = [...starts].filter((i) => i >= span[0] && i < span[1]);
    totals.blocks += blocks.length;
    totals.reached += blocks.filter((i) => reached[i]).length;
  }
  parentPort.postMessage({ totals });
}
