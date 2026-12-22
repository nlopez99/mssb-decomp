// Buttons for games that nobody plays: { frame: buttons }.
const START = 0x1000, A = 0x100, B = 0x200, LEFT = 1, RIGHT = 2, DOWN = 4, UP = 8;

// To the title and then into the match that it shows by itself, or random ones from there on. They
// can first go through the menus: to the minigames, which start with the first one, or to the map
// of Challenge Mode.
export function presses(seed, frames, { minigame = 0, challenge = false } = {}) {
  const press = {};
  const hold = (frame, button) => {
    for (let i = 0; i < 4; i++) {
      press[frame + i] = button;
    }
  };
  for (let frame = 200; frame < 845; frame += 60) {
    hold(frame, Math.floor(frame / 60) % 2 ? START : A);
  }
  const random = (from, to, start) => {
    let x = start * 7919;
    const next = () => (x = (x * 1103515245 + 12345) % 2147483648) / 2147483648;
    const buttons = [A, A, A, A, LEFT, RIGHT, DOWN, UP, LEFT, RIGHT, DOWN, UP, START, B, 0x400, 0x800, 0x20, 0x40, 0x10];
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
  if (challenge) {
    for (let frame = 880; frame < 1640; frame += 45) {
      hold(frame, frame === 1285 ? DOWN : A); // to the second line of the main menu
    }
    hold(1690, START); // leaves out a conversation
  }
  if (seed || challenge) {
    random(challenge ? 1790 : minigame ? 2500 : 720, frames, seed);
  }
  return press;
}
