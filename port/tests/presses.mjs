// Buttons for games that nobody plays: { frame: buttons }, for HeadlessGame.play.
const START = 0x1000, A = 0x100, B = 0x200, X = 0x400, Y = 0x800, LEFT = 1, RIGHT = 2, DOWN = 4, UP = 8;
const ALL = [A, A, A, A, LEFT, RIGHT, DOWN, UP, LEFT, RIGHT, DOWN, UP, START, B, X, Y, 0x20, 0x40, 0x10];
const CHOOSE = [A, A, A, LEFT, RIGHT, DOWN, UP]; // the others can undo what is chosen

// The lines of the main menu.
export const MODES = ['exhibition', 'challenge', 'toy-field', 'minigames', 'practice'];

// Random numbers from 0 to 1, always the same ones.
function numbers(x) {
  return () => (x = (x * 1103515245 + 12345) % 2147483648) / 2147483648;
}

// To the title and then into the match that it shows by itself, or random ones from there on. They
// can first go through the menus: to one of the minigames, which start with the first one, or to a
// line of the main menu. Practice has five subjects.
export function presses(seed, frames, { minigame = 0, mode, subject = 0 } = {}) {
  const press = {};
  const hold = (frame, button) => {
    for (let i = 0; i < 4; i++) {
      press[frame + i] = button;
    }
  };
  for (let frame = 200; frame < 845; frame += 60) {
    hold(frame, Math.floor(frame / 60) % 2 ? START : A);
  }
  const random = (from, to, start, buttons = ALL) => {
    const next = numbers(start * 7919);
    for (let frame = from; frame < to; frame += 8 + Math.floor(next() * 24)) {
      hold(frame, buttons[Math.floor(next() * buttons.length)]);
    }
  };
  if (minigame) {
    random(720, 1890, 7);
    for (let frame = 1920; frame < frames; frame += 40) {
      hold(frame, [A, A, START, B][frame / 40 % 4]);
    }
  }
  if (mode) {
    const menus = [{ first: 1285, line: MODES.indexOf(mode), next: DOWN }, { first: 1480, line: mode === 'practice' ? subject : 0, next: RIGHT }];
    for (const { first, line, next } of menus) {
      for (let i = 0; i < line; i++) {
        hold(first + 20 * i, next);
      }
    }
    for (let frame = 880; frame < 1640; frame += 45) {
      if (!menus.some(({ first, line }) => frame >= first && frame < first + 20 * line + 10)) {
        hold(frame, A);
      }
    }
    hold(1690, START); // leaves out a conversation
  }
  const chosen = { exhibition: 5000, 'toy-field': 2600 }[mode];
  if (chosen) {
    random(1790, chosen, seed, CHOOSE);
    random(chosen, frames, seed + 1);
  } else if (seed || mode) {
    random(mode ? 1790 : minigame ? 2500 : 720, frames, seed);
  }
  return press;
}

// Moves the sticks and triggers of the first controller as well, holds buttons for longer, and plays
// with up to three more controllers: { frame: the state of all four }. The others press A until they
// have joined (in Exhibition on the screen with the captains, for less than half a second), then
// they only choose, and from `start` on they press anything.
export function crowd(press, frames, { seed, players, mode, start = 2600 }) {
  const JOINED = 1790, tap = mode === 'exhibition' ? 1365 : JOINED;
  const all = {}, pads = [0, 1, 2, 3].slice(0, players).map((i) => ({ next: numbers((seed * 4 + i + 1) * 6101), change: start, tap }));
  for (let frame = 0; frame < frames; frame++) {
    const state = new DataView(new ArrayBuffer(48));
    for (let i = 0; i < 4; i++) {
      const pad = pads[i], at = i * 12;
      if (!pad) {
        state.setInt8(at + 10, -1); // not connected
        continue;
      }
      const { next } = pad;
      if (frame === pad.change) {
        const angle = next() * 2 * Math.PI, strength = next() < 0.3 ? 0 : 20 + next() * 70;
        pad.stick = [Math.cos(angle) * strength, Math.sin(angle) * strength];
        pad.other = next() < 0.1 ? [next() * 160 - 80, next() * 160 - 80] : [0, 0];
        pad.triggers = [0, 0].map(() => (next() < 0.1 ? next() * 255 : 0));
        pad.held = next() < 0.3 ? [A, A, B, 0x20, 0x40][Math.floor(next() * 5)] : 0;
        pad.change += 5 + Math.floor(next() * 50);
      }
      if (frame === pad.tap) {
        const buttons = frame < JOINED ? [A] : frame < start ? CHOOSE : ALL;
        pad.button = buttons[Math.floor(next() * buttons.length)];
        pad.until = frame + 4;
        pad.tap += 8 + Math.floor(next() * (frame < JOINED ? 4 : 24));
      }
      const tapped = i === 0 ? press[frame] : frame < pad.until && pad.button;
      state.setUint16(at, tapped | pad.held, true);
      if (pad.stick) {
        [...pad.stick, ...pad.other].forEach((value, k) => state.setInt8(at + 2 + k, value));
        pad.triggers.forEach((value, k) => state.setUint8(at + 6 + k, value));
      }
    }
    all[frame] = new Uint8Array(state.buffer);
  }
  return all;
}
