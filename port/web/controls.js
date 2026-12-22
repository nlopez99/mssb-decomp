// Turns the keyboard, gamepads and buttons on the screen into GameCube controllers.
const BUTTONS = {
  Left: 0x0001, Right: 0x0002, Down: 0x0004, Up: 0x0008, Z: 0x0010, R: 0x0020, L: 0x0040, A: 0x0100, B: 0x0200,
  X: 0x0400, Y: 0x0800, Start: 0x1000,
};
// Same keys as in the online version of the game.
const KEYS = {
  KeyX: 'A', KeyZ: 'B', KeyS: 'X', KeyA: 'Y', KeyD: 'Z', KeyQ: 'L', KeyW: 'R', Enter: 'Start',
  KeyT: 'Up', KeyG: 'Down', KeyF: 'Left', KeyH: 'Right',
};
const STICK_KEYS = { ArrowLeft: [0, -1], ArrowRight: [0, 1], ArrowUp: [1, 1], ArrowDown: [1, -1] };
const C_STICK_KEYS = { KeyJ: [0, -1], KeyL: [0, 1], KeyI: [1, 1], KeyK: [1, -1] };
const LIGHTER = ['ShiftLeft', 'ShiftRight'];
// The browser's standard layout, from the lower face button on.
const GAMEPAD = ['A', 'B', 'X', 'Y', 'Z', 'Z', null, null, null, 'Start', null, null, 'Up', 'Down', 'Left', 'Right'];

const DEAD_ZONE = 0.12;
const PLAYERS = 4, BYTES = 12; // per controller, see Pad in port/src/host/platform.c

// The game itself ignores the first 15 of about 100 steps of a stick.
function tilt(x, y) {
  const size = Math.hypot(x, y);
  if (size <= DEAD_ZONE) {
    return [0, 0];
  }
  const reach = 15 + 85 * Math.min(1, (size - DEAD_ZONE) / (0.95 - DEAD_ZONE));
  return [Math.round(x / size * reach), Math.round(y / size * reach)];
}

export class Controls {
  // Calls `changed` with the state of all four controllers whenever it changes.
  constructor(changed) {
    this.changed = changed;
    this.keys = new Set(); // in the order in which they were pressed
    this.touches = new Set(); // names of buttons
    this.touchStick = [0, 0];
    this.pads = new Uint8Array(PLAYERS * BYTES);
    this.stopping = new AbortController();
    const { signal } = this.stopping;
    addEventListener('keydown', (event) => this.key(event, true), { signal });
    addEventListener('keyup', (event) => this.key(event, false), { signal });
    addEventListener('blur', () => this.release(), { signal });
    document.addEventListener('visibilitychange', () => this.release(), { signal });
  }

  key(event, down) {
    const { code } = event;
    const known = KEYS[code] || STICK_KEYS[code] || C_STICK_KEYS[code] || LIGHTER.includes(code);
    const elsewhere = event.target.closest?.('button, select, input, a, textarea, summary');
    if (!known || event.metaKey || event.ctrlKey || event.altKey || (down && elsewhere)) {
      return;
    }
    if (down) {
      event.preventDefault();
      if (!event.repeat) {
        this.keys.add(code);
      }
    } else {
      this.keys.delete(code);
    }
    this.update();
  }

  touch(button, down) {
    if (down) {
      this.touches.add(button);
    } else {
      this.touches.delete(button);
    }
    this.update();
  }

  release() {
    this.keys.clear();
    this.touches.clear();
    this.touchStick = [0, 0];
    this.update();
  }

  // Browsers do not report changes of gamepads, so the page calls this before every picture.
  update() {
    const pads = new Uint8Array(PLAYERS * BYTES), view = new DataView(pads.buffer);
    const gamepads = [...navigator.getGamepads?.() ?? []].filter((gamepad) => gamepad?.connected);
    for (let player = 0; player < PLAYERS; player++) {
      const at = player * BYTES, gamepad = gamepads[player];
      const names = new Set(gamepad ? GAMEPAD.filter((name, i) => name && gamepad.buttons[i]?.pressed) : []);
      let stick = gamepad ? tilt(gamepad.axes[0] ?? 0, -(gamepad.axes[1] ?? 0)) : [0, 0];
      let cStick = gamepad ? tilt(gamepad.axes[2] ?? 0, -(gamepad.axes[3] ?? 0)) : [0, 0];
      const triggers = [6, 7].map((i) => Math.round((gamepad?.buttons[i]?.value ?? 0) * 255));
      if (player === 0) {
        for (const code of this.keys) {
          names.add(KEYS[code]);
        }
        for (const name of this.touches) {
          names.add(name);
        }
        const size = LIGHTER.some((code) => this.keys.has(code)) ? 0.5 : 1;
        stick = this.fromKeys(STICK_KEYS, size) ?? (this.touchStick.some(Boolean) ? tilt(...this.touchStick) : stick);
        cStick = this.fromKeys(C_STICK_KEYS, 1) ?? cStick;
      }
      ['L', 'R'].forEach((name, i) => {
        if (names.has(name)) {
          triggers[i] = 255;
        } else if (triggers[i] > 230) { // the click at the end
          names.add(name);
        }
      });
      let buttons = 0;
      for (const name of names) {
        buttons |= BUTTONS[name] ?? 0;
      }
      view.setUint16(at, buttons, true);
      [...stick, ...cStick].forEach((value, i) => view.setInt8(at + 2 + i, value));
      pads.set(triggers, at + 6);
      view.setInt8(at + 10, player === 0 || gamepad ? 0 : -1);
    }
    if (pads.some((byte, i) => byte !== this.pads[i])) {
      this.pads = pads;
      this.changed(pads.slice());
    }
  }

  // Of two opposite keys the last one counts.
  fromKeys(keys, size) {
    const directions = [0, 0];
    for (const code of this.keys) {
      if (keys[code]) {
        directions[keys[code][0]] = keys[code][1];
      }
    }
    return directions.some(Boolean) ? tilt(directions[0] * size, directions[1] * size) : null;
  }

  rumble(player, on) {
    const gamepad = [...navigator.getGamepads?.() ?? []].filter((one) => one?.connected)[player];
    const motor = gamepad?.vibrationActuator;
    if (motor) {
      const effect = on ? motor.playEffect?.('dual-rumble', { duration: 5000, strongMagnitude: 0.8, weakMagnitude: 0.5 }) : motor.reset?.();
      effect?.catch(() => {});
    }
  }

  close() {
    this.stopping.abort();
  }
}

// Buttons on the screen. Every element with data-button acts like that button, and the one with
// data-stick like the control stick. A thumb may slide from one button to the next.
export function connectTouch(area, controls) {
  const pointers = new Map();
  const stick = area.querySelector('[data-stick]'), knob = stick.firstElementChild;
  const moveStick = (event) => {
    const { left, top, width, height } = stick.getBoundingClientRect();
    let x = (event.clientX - left - width / 2) / (width / 2), y = (event.clientY - top - height / 2) / (height / 2);
    const size = Math.max(1, Math.hypot(x, y));
    x /= size;
    y /= size;
    controls.touchStick = [x, -y];
    knob.style.transform = `translate(${x * 60}%, ${y * 60}%)`;
    controls.update();
  };
  const press = (id, button) => {
    const before = pointers.get(id);
    if (before === button) {
      return;
    }
    pointers.set(id, button);
    if (before && ![...pointers.values()].includes(before)) {
      controls.touch(before, false);
      area.querySelector(`[data-button="${before}"]`).classList.remove('pressed');
    }
    if (button) {
      controls.touch(button, true);
      area.querySelector(`[data-button="${button}"]`).classList.add('pressed');
      navigator.vibrate?.(8);
    }
  };
  const under = (event) => document.elementFromPoint(event.clientX, event.clientY)?.closest('[data-button]')?.dataset.button ?? null;
  area.addEventListener('pointerdown', (event) => {
    event.preventDefault();
    if (stick.contains(event.target)) {
      pointers.set(event.pointerId, stick);
      moveStick(event);
    } else {
      press(event.pointerId, under(event));
    }
  });
  addEventListener('pointermove', (event) => {
    if (pointers.get(event.pointerId) === stick) {
      moveStick(event);
    } else if (pointers.has(event.pointerId)) {
      press(event.pointerId, under(event));
    }
  });
  const lift = (event) => {
    if (pointers.get(event.pointerId) === stick) {
      controls.touchStick = [0, 0];
      knob.style.transform = '';
      controls.update();
    } else if (pointers.has(event.pointerId)) {
      press(event.pointerId, null);
    }
    pointers.delete(event.pointerId);
  };
  addEventListener('pointerup', lift);
  addEventListener('pointercancel', lift);
}
