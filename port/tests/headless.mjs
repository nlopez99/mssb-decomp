// A game that runs without a browser and without pictures, as fast as it can.
import { readFileSync } from 'node:fs';

import { makeDisc } from './fake-disc.js';
import { readAddresses, readTables } from './tables.mjs';

const nothing = () => {};
globalThis.Worker = class { postMessage() {} terminate() {} };
globalThis.FileReaderSync = class { readAsArrayBuffer({ from, to, disc }) { return disc.read(from, to - from).buffer; } };
const { Game } = await import('../web/game.js');
const { OnlineGame } = await import('../web/online.js');
const { formatCard } = await import('../web/card.js');

export const MASK = 0x03FFFFFF, REACH = 0x10000; // see port/include/guest_layout.h
export const MEMORY = MASK + 1 + REACH;

// Guest memory from outside.
export class Memory {
  constructor({ memory: { buffer }, port_touched: touched = nothing }) {
    this.bytes = Buffer.from(buffer, 0, MEMORY);
    this.view = new DataView(buffer);
    this.touched = touched;
  }

  static host(address, size) { return ((address & MASK) ^ MASK) + REACH + 1 - size; }
  u8(address) { return this.bytes[Memory.host(address, 1)]; }
  u32(address) { return this.view.getUint32(Memory.host(address, 4), true); }
  f32(address) { return this.view.getFloat32(Memory.host(address, 4), true); }
  put8(address, value) { this.touched(address, 1); this.bytes[Memory.host(address, 1)] = value; }
  put32(address, value) { this.touched(address, 4); this.view.setUint32(Memory.host(address, 4), value, true); }

  text(address, most = 60) {
    let text = '';
    for (; text.length < most && this.u8(address + text.length); ) {
      text += String.fromCharCode(this.u8(address + text.length));
    }
    return text;
  }
}

// Stands in for WebGL: every constant has a value, and every function does nothing.
function screen() {
  const source = readFileSync(new URL('../web/renderer.js', import.meta.url), 'utf8');
  const gl = {};
  [...new Set([...source.matchAll(/gl\.([A-Z][A-Z0-9_]+)/g)].map((m) => m[1]))].forEach((name, i) => { gl[name] = i + 1; });
  Object.assign(gl, { TEXTURE0: 0x84C0, NEVER: 0x200 });
  for (const [, name] of source.matchAll(/gl\.([a-z]\w+)\(/g)) {
    gl[name] = name.startsWith('create') || name === 'fenceSync' ? () => ({}) : nothing;
  }
  return Object.assign(gl, {
    getExtension: () => null, getParameter: () => 256, getProgramParameter: () => true, getShaderParameter: () => true,
    getError: () => 0, getUniformBlockIndex: () => 0, getUniformLocation: () => ({}),
    checkFramebufferStatus: () => gl.FRAMEBUFFER_COMPLETE,
  });
}

// Where the game's variables are.
export const addresses = readAddresses();
const { g_d_GameSettings: settings, g_GameLogic: logic, g_Minigame: minigames } = addresses;
const disc = makeDisc(readTables());

const headless = (Base) => class extends Base {
  // `module` is a compiled build of the game. `seed` sets its clock, and with that its random
  // numbers. `minigame` is the number of the minigame that the menu starts, `stadium` the one of the
  // title's match, `contents` another disc, and `on` are functions that the game calls. `careful`
  // imitates a processor whose vectors do not calculate exactly.
  constructor(module, { minigame = 0, stadium, seed = 0, contents = disc, careful = false, ...on } = {}) {
    const gl = screen();
    super({
      module, unpacker: new WebAssembly.Module(readFileSync(new URL('../../build/port/unpack.wasm', import.meta.url))),
      file: { size: contents.size, slice: (from, to) => ({ from, to, disc: contents }) },
      canvas: { getContext: () => gl, addEventListener: nothing }, scale: 1,
      card: formatCard({ time: 1n, chip: new Uint8Array(12) }), clock: () => Date.UTC(2005, 7, 29) + seed * 1000, careful,
    }, { sound: nothing, rumble: nothing, cardWritten: nothing, log: nothing, pipeline: nothing, ...on });
    this.renderer.options.patience = 0;
    this.minigame = minigame;
    this.stadium = stadium;
    this.pads = new Uint8Array(48);
    for (let i = 1; i < 4; i++) {
      this.pads[i * 12 + 10] = 0xFF; // not connected
    }
  }

  async start(resetCode) {
    await super.start(resetCode);
    this.memory = new Memory(this.exports);
  }

  // Before every frame: chooses the stadium or the minigame.
  choose() {
    if (this.stadium !== undefined && this.memory.u8(settings + 7) === 4) {
      this.memory.put8(settings + 9, this.stadium);
    }
    if (this.minigame && this.memory.u8(settings + 7) === 7) {
      this.memory.put8(settings + 0x12, 2); // all minigames can be chosen, see fn_3_10EFAC
      if (this.memory.u8(logic + 0x11E) === 0x1D) {
        this.memory.put8(minigames + 0x19E1, [0, 0, 1, 4, 2, 3, 5, 6][this.minigame]); // the menu's line, see lbl_3_data_21268
      }
    }
  }
};

export class HeadlessGame extends headless(Game) {
  // One frame with these buttons on the first controller, or with the state of all four, see `crowd`
  // in presses.mjs. Everything that the game reads arrives at the end of the frame.
  play(buttons = 0) {
    this.choose();
    if (typeof buttons === 'number') {
      new DataView(this.pads.buffer).setUint16(0, buttons, true);
    } else {
      this.pads.set(buttons);
    }
    this.setPads(this.pads);
    this.frame(false);
    while (this.reads.size) {
      this.finishReads(true);
    }
  }
}

export class HeadlessOnlineGame extends headless(OnlineGame) {
  look() {
    super.look();
    this.memory = new Memory(this.exports);
  }

  step(first, second, draw = false) {
    this.choose();
    super.step(first, second, draw);
  }
}

// The state of the first two controllers from `crowd` or `presses` as step() wants them.
export function words(state = 0) {
  if (typeof state === 'number') {
    return [BigInt(state), 0n];
  }
  const view = new DataView(state.buffer, state.byteOffset);
  return [view.getBigUint64(0, true), view.getBigUint64(12, true)];
}
