// Memory cards from port/web/card.js in the hands of the console's card library.
import assert from 'node:assert/strict';
import test from 'node:test';

import { cardSize, formatCard } from '../web/card.js';
import { start } from './module.mjs';

function insert(image) {
  const memory = () => new Uint8Array(game.exports.memory.buffer);
  const game = start({
    card_size: (slot) => (slot === 0 && image ? cardSize(image) : 0),
    card_read: (slot, offset, to, length) => { memory().set(image.subarray(offset, offset + length), to); },
    card_write: (slot, offset, from, length) => { image.set(memory().subarray(from, from + length), offset); },
  });
  return (name, ...values) => {
    game.exports[name](...values);
    assert.deepEqual(game.messages.splice(0), []);
  };
}

test('a new card takes a save and keeps it', () => {
  const image = formatCard();
  insert(image)('card_save', 1234);
  insert(image)('card_load', 1234);
});

test('a card from another console works', () => {
  // Same as a new card, but with a chip number and a time.
  const image = formatCard(), view = new DataView(image.buffer), chip = [7, 200, 31, 4, 5, 66, 7, 80, 9, 10, 110, 12];
  view.setBigUint64(12, 0x0012345678ABCDEFn);
  let random = view.getBigInt64(12);
  const next = () => { random = BigInt.asIntN(64, random * 1103515245n + 12345n) >> 16n; };
  chip.forEach((byte, i) => {
    next();
    image[i] = byte + Number(random & 0xFFn);
    next();
    random &= 0x7FFFn;
  });
  let sum = 0, inverted = 0;
  for (let at = 0; at < 0x1FC; at += 2) {
    sum += view.getUint16(at);
    inverted += view.getUint16(at) ^ 0xFFFF;
  }
  view.setUint16(0x1FC, sum);
  view.setUint16(0x1FE, inverted);
  insert(image)('card_save', 99);
  insert(image)('card_load', 99);
});

test('no card', () => insert(null)('card_missing'));

test('the game can format a blank card', () => {
  const image = new Uint8Array(0x80000).fill(0xFF);
  insert(image)('card_format');
  insert(image)('card_save', 5);
  insert(image)('card_load', 5);
});
