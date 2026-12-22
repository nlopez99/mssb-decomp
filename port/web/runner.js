// Runs the game at the right speed and keeps its data. The page talks to it with messages, see
// port/web/main.js, because it usually lives in a worker.
import { blobReader } from './blob.js';
import { formatCard } from './card.js';
import { Disc, DiscError } from './disc.js';
import { Game } from './game.js';
import { FRAME, Pacer, Quality } from './pace.js';
import { SHADER_VERSION } from './shaders.js';
import { load, save } from './storage.js';

const LINES = 40; // of the game's messages, for a report

async function compile(name) {
  const url = new URL(name, import.meta.url);
  const response = await fetch(url);
  if (!response.ok) {
    throw new Error(`${name} is missing on the server (${response.status}).`);
  }
  // Compiling during the download needs the right type from the server.
  return response.headers.get('content-type')?.startsWith('application/wasm')
    ? WebAssembly.compileStreaming(response) : WebAssembly.compile(await response.arrayBuffer());
}

export class Runner {
  constructor(post) {
    this.post = post;
    this.lines = [];
    this.modules = Promise.all([compile('game.wasm'), compile('unpack.wasm')]);
    this.modules.catch(() => {}); // open() reports it
  }

  receive(message) {
    this[message.type](message).catch((error) => this.fail(error));
  }

  // ---- Messages from the page ----

  // Looks at a disc image.
  async open({ file }) {
    try {
      new Disc(blobReader(file), file.size, null).open();
    } catch (error) {
      this.post({ type: 'refused', message: error instanceof DiscError ? error.message : `The file cannot be read. ${error.message}` });
      return;
    }
    this.file = file;
    await this.modules;
    this.post({ type: 'opened', name: file.name });
  }

  async start({ canvas, scale, automatic, sound, refresh }) {
    await this.claim();
    this.sound = sound;
    const [module, unpacker] = await this.modules;
    this.card = await this.loadCard();
    this.shaders = await this.loadShaders();
    this.game = new Game({ module, unpacker, file: this.file, canvas, scale, card: this.card }, {
      sound: (samples) => this.sound?.postMessage(samples, [samples.buffer]),
      rumble: (controller, on) => this.post({ type: 'rumble', controller, on }),
      cardWritten: () => this.cardWritten(),
      pipeline: (key) => this.newShader(key),
      log: (text) => this.log(text),
    });
    canvas.addEventListener('webglcontextlost', (event) => {
      event.preventDefault();
      this.running = false;
      this.log('The browser took the graphics processor away.');
    });
    canvas.addEventListener('webglcontextrestored', () => {
      this.game.renderer.restore();
      this.run();
    });
    const known = this.shaders.splice(0);
    await this.game.renderer.prepare(known, (done, total) => this.post({ type: 'progress', done, total }));
    await this.game.start();
    this.quality = automatic ? new Quality(scale) : null;
    this.pacer = new Pacer(refresh);
    this.post({ type: 'started' });
    this.run();
  }

  async input({ pads }) {
    this.game?.setPads(pads);
  }

  async picture({ scale, automatic }) {
    this.quality = automatic ? new Quality(scale) : null;
    this.game?.setScale(scale);
  }

  // Before the page goes away.
  async save() {
    await this.saveCard();
    await this.saveShaders();
  }

  // ---- Frames ----

  run() {
    this.running = true;
    this.pacer.reset();
    this.clearStatistics();
    requestAnimationFrame(this.refresh);
  }

  refresh = (now) => {
    if (!this.running) {
      return;
    }
    requestAnimationFrame(this.refresh);
    const frames = this.pacer.frames(now, performance.now());
    if (frames === 0) {
      return;
    }
    const started = performance.now();
    try {
      for (let i = frames; i > 0 && this.game.restartCode === undefined; i--) {
        this.game.frame(i === 1);
      }
    } catch (error) {
      this.fail(error);
      return;
    }
    if (this.game.restartCode !== undefined) {
      this.restart();
      return;
    }
    this.observe(now, frames, performance.now() - started);
  };

  async restart() {
    this.running = false;
    try {
      await this.game.start(this.game.restartCode);
    } catch (error) {
      this.fail(error);
      return;
    }
    this.run();
  }

  // ---- Statistics ----

  clearStatistics() {
    this.numbers = { since: performance.now(), frames: 0, pictures: 0, busy: 0, longest: 0 };
    this.before = { ...this.game.renderer.stats };
    this.shown = undefined;
  }

  observe(now, frames, busy) {
    const { numbers, game } = this;
    if (this.shown !== undefined && this.quality) {
      const scale = this.quality.observe(now - this.shown, busy);
      if (scale !== game.renderer.scale) {
        this.log(`Changing the resolution from ${game.renderer.scale} to ${scale}`);
        game.setScale(scale);
        this.post({ type: 'scale', scale });
      }
    }
    this.shown = now;
    numbers.frames += frames;
    numbers.pictures++;
    numbers.busy += busy;
    numbers.longest = Math.max(numbers.longest, busy);
    const time = performance.now() - numbers.since;
    if (time >= 500) {
      const { stats } = game.renderer, { before } = this, per = (name) => (stats[name] - before[name]) / numbers.pictures;
      this.latest = {
        speed: numbers.frames * FRAME / time, pictures: numbers.pictures * 1000 / time, busy: numbers.busy / numbers.pictures,
        longest: numbers.longest, draws: per('draws'), triangles: per('indices') / 3, uploaded: per('uploaded'),
        shaders: stats.compiled, waited: stats.waited, scale: game.renderer.scale, frame: game.frames,
      };
      this.post({ type: 'statistics', numbers: this.latest });
      this.clearStatistics();
      this.shown = now;
    }
  }

  // ---- Problems ----

  log(text) {
    this.lines.push(`${this.game?.frames ?? 0}: ${text}`);
    this.lines.splice(0, this.lines.length - LINES);
    this.post({ type: 'log', text });
  }

  fail(error) {
    this.running = false;
    const { renderer, frames } = this.game ?? {};
    const report = [
      `${error?.name}: ${error?.message}`, error?.stack, '',
      `Frame ${frames ?? '-'}, ${navigator.userAgent}`,
      `Graphics: ${renderer?.describe() ?? '-'}, scale ${renderer?.scale}`,
      `Last numbers: ${JSON.stringify(this.latest)}`, '', ...this.lines,
    ].join('\n');
    this.post({ type: 'failed', message: String(error?.message ?? error), known: error instanceof DiscError, report });
    this.save().catch(() => {});
  }

  // ---- What stays in the browser ----

  // Two games at once would overwrite each other's memory card.
  claim() {
    return new Promise((resolve, reject) => {
      if (!navigator.locks) {
        resolve();
        return;
      }
      navigator.locks.request('mssb-port', { ifAvailable: true }, (lock) => {
        if (!lock) {
          reject(new Error('The game already runs in another tab.'));
          return undefined;
        }
        resolve();
        return new Promise(() => {}); // until the page closes
      }).catch(reject);
    });
  }

  async loadCard() {
    try {
      return await load('card') ?? formatCard();
    } catch (error) {
      this.post({ type: 'unsaved', message: `This browser cannot keep saved games (${error.message}).` });
      return formatCard();
    }
  }

  // The game writes a save in many small steps.
  cardWritten() {
    this.unsaved = true;
    clearTimeout(this.cardTimer);
    this.cardTimer = setTimeout(() => this.saveCard(), 500);
  }

  async saveCard() {
    if (!this.unsaved) {
      return;
    }
    this.unsaved = false;
    try {
      await save('card', this.card);
      this.post({ type: 'saved' });
    } catch (error) {
      this.unsaved = true;
      this.post({ type: 'unsaved', message: `The memory card could not be stored (${error.message}).` });
    }
  }

  async loadShaders() {
    const stored = await load('shaders').catch(() => undefined);
    return stored?.version === SHADER_VERSION ? stored.keys : [];
  }

  newShader(key) {
    this.shaders.push(key);
    clearTimeout(this.shaderTimer);
    this.shaderTimer = setTimeout(() => this.saveShaders(), 2000);
  }

  async saveShaders() {
    if (this.shaders) {
      await save('shaders', { version: SHADER_VERSION, keys: this.shaders }).catch(() => {});
    }
  }
}
