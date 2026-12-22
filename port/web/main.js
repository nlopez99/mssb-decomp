// The page: the person chooses a disc image and plays. The game itself lives in runner.js,
// normally in a worker, and both sides send each other messages.
import { Controls, connectTouch } from './controls.js';
import { Pacer } from './pace.js';
import { openSound } from './sound.js';

const get = (id) => document.getElementById(id);
const player = get('player'), canvas = get('screen'), picture = get('picture');
const touches = matchMedia('(pointer: coarse)').matches;
let send, sound, muted = false, report = '';

// ---- The game's thread ----

function drawsInWorkers() {
  try {
    const context = canvas.transferControlToOffscreen && new OffscreenCanvas(1, 1).getContext('webgl2');
    context?.getExtension('WEBGL_lose_context')?.loseContext();
    return Boolean(context);
  } catch {
    return false;
  }
}

const separate = drawsInWorkers();

async function connect() {
  if (separate) {
    const worker = new Worker(new URL('game-worker.js', import.meta.url), { type: 'module' });
    worker.onmessage = ({ data }) => receive(data);
    worker.onerror = (event) => failed({ message: event.message || 'The game could not be loaded.', report: `${event.message} ${event.filename}:${event.lineno}` });
    return (message, transfer = []) => worker.postMessage(message, transfer);
  }
  const { Runner } = await import('./runner.js');
  const runner = new Runner(receive);
  return (message) => runner.receive(message);
}

const handlers = {
  opened({ name }) {
    show('ready', 'Ready');
    get('choose').hidden = true;
    get('play').hidden = false;
    get('hint').textContent = name;
    get('play').focus();
  },
  refused({ message }) {
    show('choose', 'No disc');
    notify(message);
  },
  progress({ done, total }) {
    get('status').textContent = `Preparing ${Math.round(done / total * 100)}%`;
  },
  started() {
    show('playing', 'Playing');
    canvas.focus({ preventScroll: true });
  },
  scale({ scale }) {
    localStorage.setItem('automatic-scale', JSON.stringify({ scale, time: Date.now() }));
  },
  statistics({ numbers }) {
    get('speed').textContent = `${Math.round(numbers.pictures)} fps`;
    get('numbers').textContent = [
      `speed      ${Math.round(numbers.speed * 100)}%`,
      `pictures   ${numbers.pictures.toFixed(1)} per second`,
      `CPU        ${numbers.busy.toFixed(1)} ms, up to ${numbers.longest.toFixed(1)}`,
      `draws      ${Math.round(numbers.draws)}, ${Math.round(numbers.triangles)} triangles`,
      `sent       ${Math.round(numbers.uploaded / 1024)} KB per picture`,
      `shaders    ${numbers.shaders}, waited ${Math.round(numbers.waited)} ms`,
      `resolution ${640 * numbers.scale} × ${448 * numbers.scale}`,
    ].join('\n');
  },
  rumble: ({ controller, on }) => controls.rumble(controller, on),
  saved() {
    get('card').textContent = 'Saved. Your memory card is kept in this browser.';
  },
  unsaved({ message }) {
    get('card').textContent = message;
    notify(message);
  },
  log: ({ text }) => console.log(text),
  failed,
};

function receive(message) {
  handlers[message.type](message);
}

// ---- What the page shows ----

function show(state, status) {
  player.dataset.state = state;
  get('status').textContent = status;
}

function notify(message) {
  get('message').textContent = message;
  get('details').hidden = get('copy').hidden = get('reload').hidden = true;
  get('dismiss').hidden = false;
  get('notice').hidden = false;
}

function failed({ message, known, report: text }) {
  show('failed', 'Stopped');
  notify(message);
  report = text;
  get('report').textContent = text;
  get('details').hidden = get('copy').hidden = Boolean(known);
  get('reload').hidden = false;
  get('dismiss').hidden = true;
  get('touch').hidden = true;
  console.error(text);
}

get('dismiss').onclick = () => { get('notice').hidden = true; };
get('reload').onclick = () => location.reload();
get('copy').onclick = async () => {
  try {
    await navigator.clipboard.writeText(report);
    get('copy').textContent = 'Copied';
  } catch { // not on a secure page
    get('details').open = true;
    getSelection().selectAllChildren(get('report'));
  }
};
get('speed').onclick = () => {
  const { hidden } = get('numbers');
  get('numbers').hidden = !hidden;
  get('speed').setAttribute('aria-pressed', hidden);
  get('speed').blur();
};

// ---- Choosing the disc ----

function open(file) {
  if (file) {
    get('notice').hidden = true;
    show('choose', 'Reading');
    send({ type: 'open', file });
  }
}

get('file').onchange = (event) => {
  open(event.target.files[0]);
  event.target.value = '';
};
addEventListener('dragover', (event) => {
  event.preventDefault();
  player.classList.add('dropping');
});
addEventListener('dragleave', () => player.classList.remove('dropping'));
addEventListener('drop', (event) => {
  event.preventDefault();
  player.classList.remove('dropping');
  if (['choose', 'ready'].includes(player.dataset.state)) {
    open(event.dataTransfer.files[0]);
  }
});

// ---- Playing ----

// Strong computers start with twice the original resolution. The game lowers it if the
// graphics processor turns out to be too slow, and the next visit starts from there.
function automaticScale() {
  const known = JSON.parse(localStorage.getItem('automatic-scale') ?? 'null');
  if (known && Date.now() - known.time < 7 * 86400000) {
    return known.scale;
  }
  return touches || (navigator.hardwareConcurrency ?? 4) < 8 ? 1 : 2;
}

function pictureSettings() {
  const automatic = picture.value === 'automatic';
  return { automatic, scale: automatic ? automaticScale() : Number(picture.value) };
}

async function startSound() {
  try {
    sound = await openSound();
    sound.volume.value = muted ? 0 : 1;
  } catch (error) {
    console.warn(error.message);
    get('sound').disabled = true;
    get('sound').title = error.message;
  }
}

get('play').onclick = async () => {
  get('play').disabled = true;
  show('starting', 'Preparing');
  if (touches) {
    fill();
    get('touch').hidden = false;
  }
  await startSound();
  const surface = separate ? canvas.transferControlToOffscreen() : canvas, port = sound?.port ?? null;
  send({ type: 'start', canvas: surface, sound: port, refresh: display.interval, ...pictureSettings() }, [surface, port].filter(Boolean));
  controls.update();
  keepAwake();
};

const controls = new Controls((pads) => send?.({ type: 'input', pads }));
connectTouch(get('touch'), controls);
// Before the game starts, there is time to find out how often the display shows a picture. Slow
// devices could not tell later.
const display = new Pacer();
function poll(now) {
  requestAnimationFrame(poll);
  if (player.dataset.state === 'playing') {
    controls.update();
  } else {
    display.frames(now);
  }
}
requestAnimationFrame(poll);

picture.value = localStorage.getItem('picture') ?? 'automatic';
picture.onchange = () => {
  localStorage.setItem('picture', picture.value);
  localStorage.removeItem('automatic-scale');
  send({ type: 'picture', ...pictureSettings() });
  picture.blur();
};

get('sound').onclick = () => {
  muted = !muted;
  if (sound) {
    sound.volume.value = muted ? 0 : 1;
  }
  get('sound').classList.toggle('muted', muted);
  get('sound').blur();
};

// Phones without a fullscreen mode for parts of a page get a page without anything else.
async function fill() {
  try {
    await player.requestFullscreen();
    await screen.orientation.lock?.('landscape');
  } catch {
    if (!document.fullscreenElement) {
      document.body.classList.add('filled');
    }
  }
}

get('fullscreen').onclick = () => {
  if (document.fullscreenElement) {
    document.exitFullscreen();
  } else if (document.body.classList.contains('filled')) {
    document.body.classList.remove('filled');
  } else {
    fill();
  }
  get('fullscreen').blur();
};

async function keepAwake() {
  try {
    await navigator.wakeLock?.request('screen');
  } catch { /* the battery is low */ }
}

document.addEventListener('visibilitychange', () => {
  if (document.hidden) {
    send?.({ type: 'save' });
  } else if (player.dataset.state === 'playing') {
    sound?.resume();
    keepAwake();
  }
});
addEventListener('pointerdown', () => sound?.resume());

send = await connect();
show('choose', 'No disc');
