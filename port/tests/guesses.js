// Plays the way online play does, but with a made-up connection: the other player's inputs arrive
// late, the game guesses that they do not change, and goes back when that was wrong.

// Random numbers from 0 to 1, always the same ones for a seed.
export function random(seed) {
  let x = seed * 7919 + 1;
  return () => (x = (x * 1103515245 + 12345) % 2147483648) / 2147483648;
}

export class Guesses {
  // `game` is an OnlineGame, inputs(frame) returns the words for both players, `late` is the largest
  // delay of the other one's in frames, and `other` is 0 or 1.
  constructor(game, inputs, { seed = 1, late = 7, other = 1 } = {}) {
    this.game = game;
    this.inputs = inputs;
    this.other = other;
    this.next = random(seed);
    this.late = late;
    this.lag = 0; // of the last input that arrived
    this.known = game.frames; // the first frame whose input is missing
    this.used = new Map(); // what the other player did in frames that are not confirmed
    this.replayed = 0;
    this.wentBack = 0;
  }

  // Everything before `frame` arrives.
  receive(frame) {
    const { game } = this, now = game.frames;
    let wrong;
    for (; this.known < Math.min(frame, now); this.known++) {
      if (this.used.get(this.known) !== this.inputs(this.known)[this.other]) {
        wrong ??= this.known;
      }
      this.used.delete(this.known);
    }
    if (wrong !== undefined) {
      game.load(wrong);
      this.wentBack++;
      this.replayed += now - wrong;
      while (game.frames < now) {
        this.step(false);
      }
    }
    game.confirm(this.known);
  }

  step(draw) {
    const { frames } = this.game, now = [...this.inputs(frames)];
    if (frames >= this.known) {
      now[this.other] = this.known > 0 ? this.inputs(this.known - 1)[this.other] : 0n;
      this.used.set(frames, now[this.other]);
      this.game.save();
    }
    this.game.step(...now, draw);
  }

  // Plays up to a frame. There, nothing is a guess any more.
  play(end, draw = () => false) {
    while (this.game.frames < end) {
      const frame = this.game.frames, last = frame === end - 1;
      this.lag = last ? 0 : Math.max(0, Math.min(this.late, this.lag + Math.floor(this.next() * 5) - 2));
      this.receive(frame - this.lag);
      if (last) {
        this.known = end;
      }
      this.step(draw(frame) || last);
    }
    this.game.confirm(end);
  }
}

// Plays up to frame `to` with a wrong guess `back` frames before every `every`th one, and measures
// in milliseconds how long everything takes. Like in a match, frames that run again have no picture,
// and the next one follows at once. `rest` lets the browser do its own work.
export async function timeRecoveries(game, inputs, { to, back = 2, every = 10, draw = true, rest = () => {} }) {
  const times = { keep: [], frame: [], back: [], again: [], recovery: [], turn: [] };
  const timed = (list, run) => {
    const started = performance.now();
    run();
    list.push(performance.now() - started);
  };
  while (game.frames < to) {
    const last = game.frames + every;
    while (game.frames < last) {
      const { frames } = game, [first, second] = inputs(frames), guessed = frames >= last - back;
      timed(times.keep, () => game.save());
      timed(times.frame, () => game.step(first, guessed ? inputs(last - back - 1)[1] : second, draw));
      await rest(frames);
    }
    timed(times.turn, () => {
      timed(times.recovery, () => {
        timed(times.back, () => game.load(last - back));
        while (game.frames < last) {
          timed(times.again, () => game.step(...inputs(game.frames), false));
        }
      });
      game.save();
      game.step(...inputs(last), draw);
    });
    game.confirm(game.frames);
    await rest(game.frames);
  }
  return times;
}
