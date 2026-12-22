// The page's side of the sound. Browsers allow it only after a click.
export async function openSound() {
  const context = new AudioContext({ sampleRate: 48000, latencyHint: 'interactive' });
  if (!context.audioWorklet) {
    throw new Error('This browser only plays sound on secure pages (https or localhost).');
  }
  await context.audioWorklet.addModule(new URL('audio-worklet.js', import.meta.url));
  const speaker = new AudioWorkletNode(context, 'speaker', { numberOfInputs: 0, outputChannelCount: [2] });
  const volume = context.createGain();
  speaker.connect(volume).connect(context.destination);
  // The game sends its sound straight to the audio thread.
  const { port1, port2 } = new MessageChannel();
  speaker.port.postMessage(port1, [port1]);
  return { port: port2, volume: volume.gain, resume: () => context.resume() };
}
