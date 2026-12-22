// Reads and unpacks files from the disc, so that the game does not stop meanwhile.
import { blobReader } from './blob.js';
import { Disc, Unpacker } from './disc.js';

let disc;

onmessage = ({ data }) => {
  if (data.file) {
    disc = new Disc(blobReader(data.file), data.file.size, new Unpacker(data.unpacker));
    return;
  }
  const { id, request } = data;
  try {
    const bytes = disc.load(request);
    postMessage({ id, bytes }, bytes ? [bytes.buffer] : []);
  } catch (error) {
    postMessage({ id, error: String(error?.message ?? error) });
  }
};
