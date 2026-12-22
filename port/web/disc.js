// Reads GameCube disc images. Everything in here is synchronous, so it belongs in a worker.

// The kinds of read in port/include/platform.h.
export const TO_MEMORY = 0, TO_AUXILIARY = 1, UNPACK = 2;

const HEADER_SIZE = 0x440, GAMECUBE = 0xC2339F3D;
// The first bytes of compressed images.
const COMPRESSED = { 0x52565A01: 'RVZ', 0x57494101: 'WIA', 0x01C00BB1: 'GCZ', 0x4349534F: 'CISO', 0x504B0304: 'ZIP', 0x377ABCAF: '7z' };

// A problem with the disc image that the person can do something about.
export class DiscError extends Error {}

// Brings files into the order in which the game's memory holds them, which is backwards, and
// unpacks compressed ones. Uses the small module built from port/src/disc/unpack.c.
export class Unpacker {
  constructor(module) {
    this.exports = new WebAssembly.Instance(module).exports;
  }

  // Returns a new array, or null if the packed data is damaged.
  run(kind, data, unpacked, constants) {
    if (kind === TO_AUXILIARY) {
      return data.slice();
    }
    const { memory, reverse, unpack, __heap_base: base } = this.exports;
    const input = (base.value + 15) & ~15, output = (input + data.length + 47) & ~15;
    const size = kind === UNPACK ? unpacked : data.length, end = output + size;
    // The unpacker reads and writes up to 16 bytes at once, so there is some room around the data.
    const missing = end + 16 - memory.buffer.byteLength;
    if (missing > 0) {
      memory.grow(Math.ceil(missing / 65536));
    }
    const bytes = new Uint8Array(memory.buffer);
    bytes.set(data, input);
    if (kind !== UNPACK) {
      reverse(input, data.length, end);
    } else if (!unpack(input, data.length, end, unpacked, constants)) {
      return null;
    }
    return bytes.slice(output, end);
  }
}

export class Disc {
  // `read(offset, length)` returns a part of the image, which is `size` bytes long.
  constructor(read, size, unpacker) {
    this.source = read;
    this.size = size;
    this.unpacker = unpacker;
  }

  // Images are often cut off after the last file, and the game rounds its reads up.
  read(offset, length) {
    const available = Math.max(0, Math.min(length, this.size - offset));
    const data = available > 0 ? this.source(offset, available) : new Uint8Array(0);
    if (data.length !== available) {
      throw new DiscError('The disc image could not be read.');
    }
    if (available === length) {
      return data;
    }
    const padded = new Uint8Array(length);
    padded.set(data);
    return padded;
  }

  // What the console's loader leaves in memory: the disc's label and the table of its files.
  open() {
    const header = this.read(0, HEADER_SIZE), view = new DataView(header.buffer, header.byteOffset);
    const kind = COMPRESSED[view.getUint32(0)];
    if (kind) {
      throw new DiscError(`This image is compressed (${kind}). The port needs a plain .iso or .gcm file. Dolphin can make one: right-click the game there and choose "Convert File".`);
    }
    if (view.getUint32(0x1C) !== GAMECUBE) {
      throw new DiscError('This is not a GameCube disc image.');
    }
    const id = String.fromCharCode(...header.subarray(0, 6)), revision = header[7];
    if (id !== 'GYQE01' || revision !== 0) {
      throw new DiscError(id.startsWith('GYQ')
        ? `This is another version of the game (${id}, revision ${revision}). The port needs the American one (GYQE01, revision 0).`
        : `This is another game (${id}).`);
    }
    return { header: header.slice(0, 0x20), files: this.read(view.getUint32(0x424), view.getUint32(0x428)).slice() };
  }

  // One read as the game asks for it. Returns null if the data is damaged.
  load({ offset, length, kind, unpacked, constants }) {
    return this.unpacker.run(kind, this.read(offset, length), unpacked, constants);
  }
}
