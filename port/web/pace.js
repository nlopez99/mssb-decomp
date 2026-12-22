// Decides when to run the game's frames and at which resolution to draw them.

// The game has only one time step, that of American television.
export const FRAME = 1000 / 59.94;

const MOST = 4; // of the game's frames per picture. Devices that need more play in slow motion.
const PAUSE = 250; // milliseconds without a picture, for instance in another tab
const MEASURED = 120; // pictures
const INACCURACY = 4; // of the browser's times, in milliseconds

// Turns the display's refreshes into the game's frames. No two clocks agree exactly, so this
// follows the display's rhythm: at 60 pictures per second each one shows the next frame.
export class Pacer {
  // `interval` is the time between two refreshes of the display, if it is known already.
  constructor(interval) {
    if (interval) {
      this.follow(interval, 1000);
    }
    this.reset();
  }

  reset() {
    this.last = undefined;
    this.due = 0;
    this.intervals = [];
  }

  // How many frames to run now. Only the last one needs drawing. `now` is the time of the refresh
  // and `started` the present.
  frames(now, started = now) {
    if (started - now > this.interval * 1.5) { // some browsers keep old requests in a queue
      now += Math.floor((started - now) / this.interval) * this.interval;
    }
    const elapsed = now - this.last;
    if (elapsed <= 0) {
      return 0;
    }
    this.last = now;
    if (!(elapsed <= PAUSE)) {
      this.due = 0;
      return 1;
    }
    this.measure(elapsed);
    this.due += this.interval ? Math.max(1, Math.round(elapsed / this.interval)) * this.rate : elapsed / FRAME + 0.05;
    const frames = Math.min(Math.floor(this.due + 1e-6), MOST);
    this.due = Math.min(this.due - frames, 1);
    return frames;
  }

  measure(elapsed) {
    const { intervals } = this;
    intervals.push(elapsed);
    if (intervals.length % 10 !== 0) {
      return;
    }
    intervals.splice(0, intervals.length - MEASURED);
    // Short intervals are single refreshes, others are several because something took too long. On
    // slow devices all of them may be several. Then the refresh known from before still fits.
    const refreshes = (one, interval) => Math.max(1, Math.round(one / interval));
    const sum = (what) => intervals.reduce((total, one) => total + what(one), 0);
    let single = [...intervals].sort((a, b) => a - b)[Math.floor(intervals.length / 5)];
    if (single > this.interval * 1.2 && sum((one) => Math.abs(one / this.interval - refreshes(one, this.interval))) < intervals.length * 0.1) {
      single = this.interval;
    }
    const time = sum((one) => one);
    this.follow(time / sum((one) => refreshes(one, single)), time);
  }

  // Sets the time between two refreshes, which took `time` to measure.
  follow(interval, time) {
    this.interval = interval;
    this.rate = interval / FRAME; // frames per refresh
    // Prefer a steady rhythm to the exact speed. Nobody notices half a percent.
    const tolerance = 0.005 + INACCURACY / time;
    for (let i = 1; i <= 6; i++) {
      const steady = Math.round(this.rate * i) / i;
      if (steady > 0 && Math.abs(steady / this.rate - 1) < tolerance) {
        this.rate = steady;
        break;
      }
    }
  }
}

// Sizes of a console pixel in the picture.
export const SCALES = [0.5, 0.625, 0.75, 1, 1.5, 2, 3];

// Lowers the resolution when the graphics processor is what makes pictures late.
export class Quality {
  constructor(scale) {
    this.scale = scale;
    this.best = scale;
    this.steps = 0; // that did not help
    this.finished = false;
    this.rest(1500);
  }

  // Shaders and textures arrive at the start and after a change, so wait a little.
  rest(time) {
    this.pause = time;
    this.time = this.busy = this.pictures = 0;
  }

  // Takes the time since the last picture and how much of it the CPU worked. Returns the
  // scale to use from now on.
  observe(interval, busy) {
    if (this.finished || interval > PAUSE) {
      return this.scale;
    }
    if (this.pause > 0) {
      this.pause -= interval;
      return this.scale;
    }
    this.time += interval;
    this.busy += busy;
    this.pictures++;
    if (this.time < 2000) {
      return this.scale;
    }
    const mean = this.time / this.pictures, late = mean > FRAME * 1.2, waiting = this.busy < this.time * 0.7;
    // Some displays only show 30 pictures per second, whatever we do. Then give up.
    if (this.before !== undefined) {
      this.steps = mean > this.before * 0.9 ? this.steps + 1 : 0;
      this.before = undefined;
      if (this.steps === 0) {
        this.best = this.scale;
      } else if (this.steps === 2) {
        this.scale = this.best;
        this.finished = true;
        return this.scale;
      }
    }
    const lower = SCALES.filter((scale) => scale < this.scale).pop();
    if (late && waiting && lower) {
      this.before = mean;
      this.scale = lower;
      this.rest(500);
    } else {
      this.rest(0);
    }
    return this.scale;
  }
}
