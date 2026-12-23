// The game for two computers that play against each other. Both run it with the same inputs. Each
// guesses what the other player does until it knows, and after a wrong guess the game goes back
// and runs the last frames again. This needs the build of `port/build.py online`.
//
// Both sides need the same disc, memory card and clock. After that, only the inputs decide what
// happens: files arrive a fixed number of frames after the game asked for them, however fast the
// computer is. See port/README.md#online-play.
import { Game } from './game.js';

export const WINDOW = 8; // how many states it remembers, and how many frames it can go back
const KEEP_EVERY = 4; // frames. The longer it waits, the more has changed.
const RESTART = 2 * WINDOW; // frames from the wish to restart until it happens, so it was no wrong guess

// A file arrives this many frames after the request, and one more for every so many bytes. If it is
// not there by then, the game waits. Music has more time.
const READ_FRAMES = 2;
const READ_BYTES = 0x40000;

const SOUNDS = 64; // frames that can wait until they are confirmed
const NOT_CONNECTED = 0xFF;

export class OnlineGame extends Game {
  // `parts` and `on` are those of Game, with these differences: `parts.clock` has to give the same
  // time on both sides, and `parts.module` is online.wasm. on.sound() and on.cardWritten() are only
  // called for frames that are confirmed. For tests, `parts.careful` makes any processor calculate
  // like one whose vectors are not exact.
  constructor(parts, on) {
    super(parts, { ...on, sound: (samples) => { this.sound = samples; }, rumble: (controller, now) => { this.rumbling[controller] = now; } });
    this.out = on;
    this.rumbling = [false, false, false, false];
    this.felt = [false, false, false, false];
    this.fetched = new Map(); // data from the disc, by request
    this.names = new Map(); // of the requests that the worker still works on
    this.sounds = []; // of the last frames
    this.cardLog = []; // what writes to the memory card replaced
    this.confirmed = 0;
  }

  begin(instance, resetCode) {
    this.states = []; // the page's part of them
    this.waiting = undefined; // { code, until }, if the game wants to restart
    instance.exports.port_be_careful(this.parts.careful ? 1 : 0); // sees for itself if it has to
    super.begin(instance, resetCode);
    if (!this.exports.state_start(WINDOW)) {
      throw new Error('There is not enough memory to play online.');
    }
    this.remember(0);
  }

  // When the memory grows, the old views of it become useless.
  look() {
    this.bytes = new Uint8Array(this.exports.memory.buffer);
    this.renderer.look(this.exports.memory.buffer);
  }

  remember(number) {
    this.states.push({ frame: this.frames, number, reads: new Map(this.reads) });
    if (this.states.length > WINDOW + 1) {
      this.states.shift();
    }
  }

  // ---- Frames ----

  // Runs one frame with the inputs of both players, as the first eight bytes of a Pad in
  // port/src/host/platform.c. `draw` is false for frames that nobody will see.
  step(first, second, draw = true) {
    this.sound = undefined;
    if (this.waiting) {
      this.wait();
    } else {
      this.play(first, second, draw);
    }
    this.sounds[(this.frames - 1) % SOUNDS] = this.sound;
    if (draw) {
      this.rumbling.forEach((now, controller) => {
        if (now !== this.felt[controller]) {
          this.felt[controller] = now;
          this.out.rumble(controller, now);
        }
      });
    }
  }

  play(first, second, draw) {
    // Not after the frame, because the page may still change something there.
    if (this.frames - this.states.at(-1).frame >= KEEP_EVERY) {
      this.save();
    }
    const pads = new DataView(this.held.buffer);
    pads.setBigUint64(0, first, true);
    pads.setBigUint64(12, second, true);
    this.held[10] = this.held[22] = 0;
    this.held[34] = this.held[46] = NOT_CONNECTED;
    this.pressed.fill(0);
    for (const [id, { due }] of this.reads) {
      if (due <= this.frames) {
        this.deliver(id, this.fetch(id));
      }
    }
    this.frame(draw);
  }

  // Remembers the present state, before a frame that may have to run again.
  save() {
    if (!this.waiting && this.states.at(-1).frame !== this.frames) {
      this.remember(this.exports.state_keep());
    }
  }

  // Goes back to the state in which `frames` had this value.
  load(frame) {
    while (this.cardLog.length > 0 && this.cardLog.at(-1).frame >= frame) {
      const { offset, old } = this.cardLog.pop();
      this.parts.card.set(old, offset);
    }
    const restart = this.waiting ?? this.restarted;
    if (restart && frame < restart.until && frame >= restart.until - RESTART) {
      this.waiting = restart; // nothing else happened in these frames
      this.frames = frame;
      return;
    }
    const at = this.states.findIndex((state) => state.frame === frame);
    if (at < 0 || !this.exports.state_back(this.states[at].number)) {
      throw new Error(`The game cannot go back from frame ${this.frames} to ${frame}.`);
    }
    this.states.length = at + 1;
    this.waiting = undefined;
    this.frames = frame;
    this.reads = new Map(this.states[at].reads);
  }

  // The game does nothing between its wish to restart and the restart.
  wait() {
    this.frames++;
    if (this.frames === this.waiting.until) {
      this.restarted = this.waiting;
      this.begin(new WebAssembly.Instance(this.parts.module, this.environment()), this.waiting.code);
    }
  }

  // Nothing before this frame will change any more.
  confirm(frame) {
    for (; this.confirmed < frame; this.confirmed++) {
      const samples = this.sounds[this.confirmed % SOUNDS];
      if (samples) {
        this.out.sound(samples);
      }
    }
    if (this.cardLog.length > 0 && this.cardLog.at(-1).frame < frame) {
      this.cardLog = [];
      this.out.cardWritten();
    }
    for (const [name, { until }] of this.fetched) {
      if (until < frame) {
        this.fetched.delete(name);
      }
    }
  }

  // The same on both sides if they are in the same state.
  sum() {
    if (this.waiting) {
      return 0;
    }
    this.save();
    return this.exports.state_sum();
  }

  // ---- What the game asks for ----

  imports() {
    const imports = super.imports();
    return {
      ...imports,
      grown: () => this.look(),
      restart: (code) => { this.waiting = { code, until: this.frames + 1 + RESTART }; },
      card_write: (slot, offset, from, length) => {
        this.cardLog.push({ frame: this.frames, offset, old: this.parts.card.slice(offset, offset + length) });
        this.parts.card.set(this.bytes.subarray(from, from + length), offset);
      },
    };
  }

  // It may take `frames` or longer.
  read(id, request, to, done, frames = 0) {
    const name = [request.offset, request.length, request.kind, request.unpacked, request.constants].join();
    const usual = READ_FRAMES + Math.ceil(Math.max(request.length, request.unpacked ?? 0) / READ_BYTES);
    const due = this.frames + Math.max(usual, frames);
    this.reads.set(id, { request, to, done, due, name });
    const known = this.fetched.get(name);
    if (known) {
      known.until = Math.max(known.until, due);
      return;
    }
    this.fetched.set(name, { until: due });
    this.serial = (this.serial ?? 0) + 1;
    this.names.set(this.serial, name);
    this.worker.postMessage({ id: this.serial, request });
  }

  received({ id, bytes, error }) {
    const wanted = this.fetched.get(this.names.get(id));
    this.names.delete(id);
    if (wanted && !error) { // after an error, fetch() tries again and reports it
      wanted.bytes = bytes;
    }
  }

  fetch(id) {
    const { request, name } = this.reads.get(id), known = this.fetched.get(name);
    if (known?.bytes !== undefined) {
      return known.bytes;
    }
    const bytes = this.disc.load(request);
    if (known) {
      known.bytes = bytes;
    }
    return bytes;
  }

  finishReads(music = false) {
    for (const id of [...this.reads.keys()]) {
      if (music || id !== 'music') {
        this.deliver(id, this.fetch(id));
      }
    }
  }
}

// ---- For the network code ----

// Where a byte of the game's memory is, see port/include/guest_layout.h.
const place = (address) => (~address & 0x03FFFFFF) + 0x10000;

// The main program's variables by their addresses on the console, for code that looks at them or
// changes them between two frames. Pointers in them lack the highest bit, 0x80000000.
export class ConsoleMemory {
  constructor(game) {
    this.game = game;
  }

  getUint8(address) {
    return this.game.bytes[place(address)];
  }

  getUint16(address) {
    return this.getUint8(address) << 8 | this.getUint8(address + 1);
  }

  getUint32(address) {
    return (this.getUint16(address) << 16 | this.getUint16(address + 2)) >>> 0;
  }

  setUint8(address, value) {
    this.fill(value, address, address + 1);
  }

  // Like that of a Uint8Array.
  fill(value, from, to) {
    this.game.exports.port_touched(from, to - from);
    this.game.bytes.fill(value, place(to - 1), place(from) + 1); // it runs backwards
  }
}

// The game for a loop that sends and receives inputs, guesses, and goes back. Ticks count from the
// present frame. `change` gets the ConsoleMemory after every frame, also after one that runs again.
// It must not depend on anything else.
export function timelineCore(game, change = () => {}) {
  const first = game.frames, memory = new ConsoleMemory(game), CHECK_EVERY = 15;
  return {
    first,
    save(tick) {
      game.save();
      return tick;
    },
    load: (tick) => game.load(first + tick),
    step(tick, p1, p2, replaying) {
      game.step(p1, p2, !replaying);
      change(memory);
    },
    // A difference stays, so it is enough to look at some of the ticks.
    checksum: (tick = 0) => (tick % CHECK_EVERY === 0 ? game.sum() : 0),
    confirm: (tick) => game.confirm(first + tick),
    released: () => game.confirmed - first,
    bytes: () => game.exports.memory.buffer.byteLength,
  };
}
