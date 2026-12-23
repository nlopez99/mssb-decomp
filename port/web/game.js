// Connects the game to the disc, the screen, the speakers, the controllers and the memory card.
// Works in a worker as well as in the page itself.
import { blobReader } from './blob.js';
import { cardSize } from './card.js';
import { Disc, DiscError, TO_AUXILIARY, Unpacker } from './disc.js';
import { Renderer } from './renderer.js';

const PAD_BYTES = 48; // four controllers, see Pad in port/src/host/platform.c
const PATIENCE = 20; // frames that may lack an effect while its shader is compiled

// Milliseconds since 1970 on the wall clock.
const localTime = () => Date.now() - new Date().getTimezoneOffset() * 60000;

export class Game {
  // `parts`:
  //   module, unpacker  compiled WebAssembly
  //   file              the disc image, a File or Blob
  //   canvas, scale     where to draw and the size of a console pixel
  //   card              the image of the memory card in slot A, or null
  //   clock             optional, the time as milliseconds since 1970
  // `on`, functions that the game calls:
  //   sound(samples), rumble(controller, on), cardWritten(), pipeline(key), log(text)
  constructor(parts, on) {
    this.parts = parts;
    this.on = on;
    this.disc = new Disc(blobReader(parts.file), parts.file.size, new Unpacker(parts.unpacker));
    this.boot = this.disc.open();
    this.frames = 0; // since the console was switched on
    this.held = new Uint8Array(PAD_BYTES);
    this.pressed = new Uint8Array(PAD_BYTES); // since the last frame
    this.renderer = new Renderer(parts.canvas, {
      scale: parts.scale, patience: PATIENCE, onPipeline: on.pipeline, onError: (text) => on.log(text),
    });
    this.setScale(parts.scale);
    this.worker = new Worker(new URL('disc-worker.js', import.meta.url), { type: 'module' });
    this.worker.onmessage = ({ data }) => this.received(data);
    this.worker.onerror = () => { this.failure = new Error('The part of the program that reads the disc did not start.'); };
    this.worker.postMessage({ file: parts.file, unpacker: parts.unpacker });
  }

  // Switches the console on, or restarts it with a code from the last run.
  async start(resetCode = 0) {
    this.begin(await WebAssembly.instantiate(this.parts.module, this.environment()), resetCode);
  }

  environment() {
    return { env: { ...this.renderer.imports(), ...this.imports() } };
  }

  begin({ exports }, resetCode) {
    this.saved = []; // the first contents of the program modules
    this.reads = new Map(); // that the game waits for, by request number
    this.restartCode = undefined;
    this.exports = exports;
    this.bytes = new Uint8Array(exports.memory.buffer);
    this.renderer.attach(exports);
    const { header, files } = this.boot;
    const at = exports.handover(header.length + files.length);
    if (!at) {
      throw new DiscError('The table of files on this disc is too large.');
    }
    this.bytes.set(header, at);
    this.bytes.set(files, at + header.length);
    exports.port_init(at, at + header.length, files.length, resetCode);
  }

  // Runs one frame. Without drawing it is much faster.
  frame(draw = true) {
    if (this.failure) {
      throw this.failure;
    }
    const { exports } = this;
    this.applyPads();
    exports.gpu_skip_frame(draw ? 0 : 1);
    exports.port_frame();
    this.frames++;
    const samples = exports.audio_take();
    if (samples > 0) {
      const from = exports.audio_buffer() >> 1;
      this.on.sound(new Int16Array(exports.memory.buffer).slice(from, from + samples * 2));
    }
  }

  // ---- Controllers ----

  setPads(pads) {
    this.held.set(pads);
    for (let at = 0; at < PAD_BYTES; at += 12) { // a short press must not get lost between frames
      this.pressed[at] |= pads[at];
      this.pressed[at + 1] |= pads[at + 1];
    }
  }

  applyPads() {
    const at = this.exports.pads();
    this.bytes.set(this.held, at);
    for (let pad = 0; pad < PAD_BYTES; pad += 12) {
      this.bytes[at + pad] |= this.pressed[pad];
      this.bytes[at + pad + 1] |= this.pressed[pad + 1];
    }
    this.pressed.fill(0);
  }

  // ---- Picture ----

  setScale(scale) {
    const { canvas } = this.parts;
    canvas.width = 640 * scale;
    canvas.height = 448 * scale;
    this.renderer.setScale(scale);
  }

  // ---- What the game asks for, see port/include/platform.h ----

  text(at, length) {
    return new TextDecoder('latin1').decode(this.bytes.slice(at, at + length));
  }

  imports() {
    const { card, clock = localTime } = this.parts;
    return {
      log: (at, length) => this.on.log(this.text(at, length).trimEnd()),
      fatal: (at, length) => { throw new Error(this.text(at, length).trimEnd()); },
      restart: (code) => { this.restartCode = code; },
      clock,
      black: (on) => { this.renderer.black = on !== 0; },
      save_module: (module, from, length) => { this.saved[module] = this.bytes.slice(from, from + length); },
      restore_module: (module, to) => { this.bytes.set(this.saved[module], to); },
      disc_read: (id, offset, length, to, kind, unpacked, constants) => {
        this.read(id, { offset, length, kind, unpacked, constants }, to, (good) => this.exports.disc_done(id, good ? 1 : 0));
      },
      disc_cancel: (id) => this.reads.delete(id),
      disc_wait: () => this.finishReads(),
      stream_read: (serial, offset, length, to, frames) => {
        this.read('music', { offset, length, kind: TO_AUXILIARY }, to, () => this.exports.stream_data(serial), frames);
      },
      rumble: (controller, on) => this.on.rumble(controller, on !== 0),
      card_size: (slot) => (slot === 0 && card ? cardSize(card) : 0),
      card_read: (slot, offset, to, length) => { this.bytes.set(card.subarray(offset, offset + length), to); },
      card_write: (slot, offset, from, length) => {
        card.set(this.bytes.subarray(from, from + length), offset);
        this.on.cardWritten();
      },
    };
  }

  // ---- Disc ----

  read(id, request, to, done) {
    this.serial = (this.serial ?? 0) + 1; // answers to older questions no longer count
    this.reads.set(id, { serial: this.serial, request, to, done });
    this.worker.postMessage({ id: this.serial, request });
  }

  received({ id: serial, bytes, error }) {
    for (const [id, read] of this.reads) {
      if (read.serial === serial) {
        if (error) {
          this.failure = new DiscError(`The disc image could not be read. ${error}`);
          return;
        }
        this.deliver(id, bytes);
      }
    }
  }

  deliver(id, bytes) {
    const { request, to, done } = this.reads.get(id);
    this.reads.delete(id);
    if (bytes) {
      this.exports.state_expect?.(to, bytes.length);
      this.bytes.set(bytes, to);
    } else {
      this.on.log(`Damaged data on the disc at 0x${request.offset.toString(16)}`);
    }
    done(bytes !== null);
  }

  // The game stops until it has everything. Answers from the worker only arrive between frames,
  // so read the same parts here.
  finishReads(music = false) {
    for (const [id, { request }] of this.reads) {
      if (music || id !== 'music') {
        this.deliver(id, this.disc.load(request));
      }
    }
  }

  close() {
    this.worker.terminate();
  }
}
