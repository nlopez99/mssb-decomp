// Plays the game's sound in the browser's audio thread. It arrives in pieces of one frame each:
// 48,000 pairs of 16-bit samples per second. The game and the sound card follow different
// clocks, so playback speeds up or slows down a little to keep a small reserve.
const CAPACITY = 1 << 14, MASK = CAPACITY - 1;
const STEADY = 2000, MOST = 8000; // reserve, in samples

class Speaker extends AudioWorkletProcessor {
  constructor() {
    super();
    this.samples = new Float32Array(CAPACITY * 2);
    this.end = 0; // of what has arrived
    this.at = 0; // position of the playback
    this.wanted = STEADY;
    this.average = 0;
    this.playing = false;
    this.port.onmessage = ({ data: source }) => {
      source.onmessage = ({ data }) => this.receive(data);
    };
  }

  receive(samples) {
    const count = samples.length >> 1;
    for (let i = 0; i < count; i++) {
      const to = (this.end + i & MASK) * 2;
      this.samples[to] = samples[i * 2] / 32768;
      this.samples[to + 1] = samples[i * 2 + 1] / 32768;
    }
    this.end += count;
    if (this.end - this.at > Math.min(this.wanted * 3 + count, CAPACITY - 256)) { // too late to be useful
      this.at = this.end - this.wanted;
      this.average = this.wanted;
    }
  }

  process(inputs, [output]) {
    const [left, right = left] = output, length = left.length;
    const reserve = this.end - this.at;
    let gain = 1, change = 0;
    if (!this.playing) {
      if (reserve < this.wanted) {
        return true;
      }
      this.playing = true;
      this.average = reserve;
      gain = 0;
      change = 1 / length;
    }
    this.average += (reserve - this.average) * 0.01;
    const error = Math.max(-1, Math.min(1, (this.average - this.wanted) / this.wanted));
    const rate = 48000 / sampleRate * (1 + error * 0.01);
    if (reserve < length * rate + 3) { // the game is late, so fade out and keep more from now on
      this.playing = false;
      this.wanted = Math.min(this.wanted + 500, MOST);
      change = -1 / length;
    }
    const { samples } = this, last = this.end - 1;
    for (let i = 0; i < length; i++) {
      const whole = Math.floor(this.at), t = this.at - whole;
      const place = (sample) => (Math.min(sample, last) & MASK) * 2;
      const a = place(whole - 1), b = place(whole), c = place(whole + 1), d = place(whole + 2);
      // A smooth curve through four samples.
      const x = 0.5 * t * (t * (2 - t) - 1), y = 0.5 * (t * t * (3 * t - 5) + 2);
      const z = 0.5 * t * (t * (4 - 3 * t) + 1), w = 0.5 * t * t * (t - 1);
      left[i] = (samples[a] * x + samples[b] * y + samples[c] * z + samples[d] * w) * gain;
      right[i] = (samples[a + 1] * x + samples[b + 1] * y + samples[c + 1] * z + samples[d + 1] * w) * gain;
      gain += change;
      this.at = Math.min(this.at + rate, this.end);
    }
    return true;
  }
}

registerProcessor('speaker', Speaker);
