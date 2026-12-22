// Memory cards. An image has the same layout as the real card's memory and as the .raw files of
// other GameCube tools.
const BLOCK = 0x2000, SYSTEM_BLOCKS = 5;

// The card library's checksum: 16-bit words, added up as they are and inverted.
function writeChecksum(view, start, end, to) {
  let sum = 0, inverted = 0;
  for (let at = start; at < end; at += 2) {
    const word = view.getUint16(at);
    sum = sum + word & 0xFFFF;
    inverted = inverted + (word ^ 0xFFFF) & 0xFFFF;
  }
  view.setUint16(to, sum === 0xFFFF ? 0 : sum);
  view.setUint16(to + 2, inverted === 0xFFFF ? 0 : inverted);
}

// An empty card, formatted for an American console. See CARDFormat.c. Has room for 59 blocks.
export function formatCard(megabits = 4) {
  const image = new Uint8Array(megabits * 0x20000).fill(0xFF), view = new DataView(image.buffer);
  image.fill(0, 0, 0x26); // the card's number, formatted at time 0; device 0; Western text
  view.setUint16(0x22, megabits);
  writeChecksum(view, 0, 0x1FC, 0x1FC);
  for (const copy of [0, 1]) {
    // The list of files.
    const list = BLOCK * (1 + copy);
    view.setInt16(list + 0x1FFA, copy);
    writeChecksum(view, list, list + 0x1FFC, list + 0x1FFC);
    // Which blocks belong together.
    const blocks = BLOCK * (3 + copy);
    image.fill(0, blocks, blocks + BLOCK);
    view.setUint16(blocks + 4, copy);
    view.setUint16(blocks + 6, image.length / BLOCK - SYSTEM_BLOCKS);
    view.setUint16(blocks + 8, SYSTEM_BLOCKS - 1);
    writeChecksum(view, blocks + 4, blocks + BLOCK, blocks);
  }
  return image;
}

// How many megabits an image has, or 0 if it is not a card.
export function cardSize(image) {
  const megabits = image.length / 0x20000;
  return [4, 8, 16, 32, 64, 128].includes(megabits) ? megabits : 0;
}
